"""ESP32 (LX6) runner: instruction results, image formats, the cycle model round trip and the profiler.

Runs build/esp32emu-asan (built with sanitizers by `make test`) on the prebuilt images in examples/esp32.
"""
import os
import re
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / 'tools'))
import esp32_cycle_compare  # noqa: E402
import esp32_hwtest24_report  # noqa: E402

EMU = ROOT / 'build' / ('esp32emu-asan' if (ROOT / 'build' / 'esp32emu-asan').exists() else 'esp32emu')
SELFTEST = ROOT / 'examples' / 'esp32' / 'selftest'
HWTEST = ROOT / 'examples' / 'esp32' / 'hwtest_cycles'
HWTEST24 = ROOT / 'examples' / 'esp32' / 'hwtest_system'
HWTEST_ALL = ROOT / 'examples' / 'esp32' / 'hwtest_all'
DIFFTEST = ROOT / 'tests' / 'esp32' / 'difftest'
SMPTEST = ROOT / 'tests' / 'esp32' / 'smptest'


def run(*args, timeout=300):
    env = dict(os.environ, ASAN_OPTIONS='detect_leaks=0')
    p = subprocess.run([str(EMU), *map(str, args)], capture_output=True, text=True, timeout=timeout, env=env)
    return p.returncode, p.stdout, p.stderr


class Esp32Tests(unittest.TestCase):
    def test_difftest_matches_reference_core(self):
        # One hash per instruction class over pseudo-random operands (integer, MAC16, FPU, loops, windows, S32C1I).
        # difftest.golden was produced by Espressif's QEMU esp32 machine running the same image
        # (tests/esp32/difftest/run.sh with QEMU_XTENSA set regenerates and compares).
        rc, out, err = run('-q', '--ms', '60000', DIFFTEST / 'difftest.elf')
        got = [l for l in out.replace('\r', '').splitlines() if l.startswith('DT ')]
        want = [l for l in (DIFFTEST / 'difftest.golden').read_text().splitlines() if l.startswith('DT ')]
        self.assertEqual(got, want)
        self.assertGreaterEqual(len(want), 140)

    def test_two_cores(self):
        # PRO CPU releases the APP CPU through ets_set_appcpu_boot_addr + DPORT_APPCPU_CTRL; both increment shared counters
        # with S32C1I (1000 in total, no lost update), and PRID tells the cores apart.
        rc, out, err = run('-q', '--ms', '2000', SMPTEST / 'smptest.elf')
        self.assertIn('SMP prid cdcd abab', out, err)
        self.assertIn('SMP counter 1000 plain 1000', out, err)
        self.assertIn('SMP END', out)

    def test_selftest_passes(self):
        rc, out, err = run('-q', '--ms', '300', SELFTEST / 'selftest.elf')
        self.assertEqual(rc, 0, err)
        self.assertIn('ST DONE 0', out, out)
        self.assertNotIn('ST FAIL', out)
        self.assertGreaterEqual(out.count('ST PASS'), 33)
        self.assertIn('ST fmt [0000beef] [-42  ] [    7] [ok] [Z]', out)

    def test_app_image_matches_elf(self):
        a = run('-q', '--ms', '300', SELFTEST / 'selftest.elf')[1]
        b = run('-q', '--ms', '300', SELFTEST / 'selftest.bin')[1]
        self.assertEqual(a, b)

    def test_flash_image_with_partition_table(self):
        # 4 MiB flash: no bootloader needed, a partition table at 0x8000 pointing at the app at 0x20000.
        app = (SELFTEST / 'selftest.bin').read_bytes()
        img = bytearray(b'\xff' * 0x20000)
        entry = bytes([0xAA, 0x50, 0x00, 0x00]) + (0x20000).to_bytes(4, 'little') + (0x100000).to_bytes(4, 'little') + b'factory'.ljust(16, b'\0') + b'\0' * 4
        img[0x8000:0x8000 + 32] = entry
        img += app
        with tempfile.TemporaryDirectory() as d:
            path = Path(d) / 'flash.bin'
            path.write_bytes(bytes(img))
            rc, out, err = run('--ms', '300', path)
        self.assertIn('ST DONE 0', out, err)
        self.assertIn('<- flash 0x03', err)   # DROM mapped from the 0x20000 app

    def test_cycle_model_round_trip(self):
        # The hwtest image measures the model's own costs: deriving a model from the emulator's
        # output must give back the defaults it ran with.
        rc, out, err = run('-q', '--ms', '1500', HWTEST / 'hwtest_cycles.elf')
        self.assertIn('HWT end', out, err)
        with tempfile.TemporaryDirectory() as d:
            log = Path(d) / 'emu.log'
            log.write_text(out)
            parsed = esp32_cycle_compare.parse(str(log))
        derived = esp32_cycle_compare.derive(parsed, 240)
        rc, model, _ = run('--print-cycle-model')
        defaults = {ln.split()[0]: int(ln.split()[1]) for ln in model.splitlines() if ln and not ln.startswith('#')}
        self.assertGreater(len(derived), 12)
        for k, v in derived.items():
            self.assertEqual(v, defaults.get(k + '@240', defaults[k]), k)   # the 240 MHz pass reads the @240 table
        self.assertEqual(parsed[(240, 'load_use')], 4.0)
        self.assertEqual(parsed[(240, 'br_taken')], 8.0)
        self.assertEqual(parsed[(80, 'add_dep')], 1.0)

    def test_cycle_model_file(self):
        with tempfile.TemporaryDirectory() as d:
            good = Path(d) / 'm.txt'
            good.write_text('# slower divide\ndiv_cycles 33\n')
            rc, out, _ = run('-q', '--ms', '1500', '--cycle-model', good, HWTEST / 'hwtest_cycles.elf')
            self.assertIn('HWT 240 quou_small 3300', out)
            bad = Path(d) / 'bad.txt'
            bad.write_text('no_such_field 1\n')
            rc, _, err = run('--cycle-model', bad, '--print-cycle-model')
            self.assertEqual(rc, 2)
            self.assertIn('unknown cycle-model field', err)

    def test_profiler(self):
        with tempfile.TemporaryDirectory() as d:
            prof, folded, lines = Path(d) / 'p.txt', Path(d) / 'f.txt', Path(d) / 'l.txt'
            rc, out, err = run('-q', '--ms', '300', '--prof', prof, '--prof-folded', folded, '--prof-lines', lines,
                               SELFTEST / 'selftest.elf')
            self.assertIn('ST DONE 0', out)
            rows = {ln.split('| ')[-1]: ln.split() for ln in prof.read_text().splitlines() if not ln.startswith('#')}
            fib = rows['fib']
            # Calls from CALL8 / RETW tracking: every CALL8 inside fib, plus the one from call_start_cpu0.
            # (GCC turns fib's second recursion into a loop, so this is not 2 * fib(26) - 1.)
            inner = [ln.split() for ln in lines.read_text().splitlines() if ln.endswith(' fib+0xe')]
            self.assertEqual(len(inner), 1, 'expected the CALL8 at fib+0xe')
            self.assertEqual(int(fib[3]), int(inner[0][1]) + 1)
            self.assertGreater(int(fib[3]), 100000)
            self.assertGreaterEqual(int(fib[2]), int(fib[1]))   # inclusive >= self
            self.assertIn('call_start_cpu0;fib;fib;fib', folded.read_text())
            self.assertIn('_WindowOverflow8', prof.read_text())
            self.assertRegex(lines.read_text(), r'\n400d[0-9a-f]{4} \d+ \d+ [0-9.]+ .* fib\+0x')

    def test_watchdog_reset_reboots_like_the_board(self):
        # tests/fixtures/hwtest_all_v1_wdt_reset.bin is the first hwtest_all image: it pulsed DPORT_PERIP_RST_EN for the timer
        # group, which brings the TIMG0 flash-boot watchdog back, and the real board answered with rst:0x7 about 0.3 s later,
        # over and over. The emulator reboots with the same ROM banner; --wdt off ignores the watchdog.
        fx = ROOT / 'tests' / 'fixtures' / 'hwtest_all_v1_wdt_reset.bin'
        out = run('-q', '--ms', '6000', fx)[1]
        self.assertGreaterEqual(out.count('HWT begin'), 2)
        self.assertIn('rst:0x7 (TG0WDT_SYS_RESET),boot:0x13 (SPI_FAST_FLASH_BOOT)', out)
        self.assertNotIn('HWT end', out)
        out = run('-q', '--wdt', 'off', '--ms', '12000', fx)[1]
        self.assertEqual(out.count('HWT begin'), 1)
        self.assertIn('HWT end', out)

    def test_hwtest24_runs_and_reports_the_cache_model(self):
        # hwtest_all (HWTEST23 + 24 + 25 in one image: what the user flashes on a board) runs unchanged in the
        # emulator and the report script recovers the cache geometry of the cost table from its probes.
        with tempfile.TemporaryDirectory() as d:
            rc, out, err = run('-q', '--ms', '12000', HWTEST_ALL / 'hwtest_all.elf')
            self.assertEqual(rc, 0, err)
            log = Path(d) / 'sys.log'
            log.write_text(out)
            self.assertIn('HWT end', out)
            self.assertNotIn('never_fired', out)
            self.assertIn('HWT 240 load_use ', out)                    # HWTEST23 rows
            self.assertIn('HWR 240 memcpy_64 ', out)                   # HWTEST25 rows
            self.assertIn('HWS 240 spi3_cpu_10M_32b ', out)
            r = esp32_hwtest24_report.parse(str(log))
            geo = esp32_hwtest24_report.cache_geometry(r['HWC'], 240)
            self.assertEqual((geo['cache_line'], geo['cache_size'], geo['cache_ways']), (32, 32768, 2))
            self.assertIn((240, 'ccompare2_l5', 'add'), r['HWQ'])
            self.assertIn((240, 'syscall_roundtrip'), r['HWT'])
            # the alarm interrupt reaches the PRO CPU even while the APP CPU is the core that is running (interrupt matrix output)
            self.assertIn('HWG 80 tg0_alarm_irq_ticks2000_20000_cycles', out)
            self.assertIn('HWG 240 tg0_alarm_irq_ticks2000_20000_cycles', out)
            self.assertTrue(any(x[:2] == ['240', 'appcpu'] for x in r['HWK']))
            # HWTEST27 (UART1 DMA through the pad loopback, pin patterns): runs at both clocks and the loopback delivers the bytes
            for mhz in ('80', '240'):
                self.assertRegex(out, r'HWD %s uart1_dma_loop_16b_115200 .* rx_len 16 rx_ok 1 ' % mhz)
                self.assertIn('HWD %s uart1_dma_tx_300b_1000000 ' % mhz, out)
                self.assertIn('HWW %s spi3_pins_mode3_4MHz ' % mhz, out)
                # HWTEST28 (ESP32fun's classic-chip paths): LEDC read back on the pad, GPIO interrupt, I2C probe, ROM SPIRead
                self.assertRegex(out, r'HWP %s ledc_1000hz_duty50 period_cycles \d{4,} ' % mhz)
                self.assertRegex(out, r'HWP %s gpio_irq_rising_to_handler_cycles [1-9]' % mhz)
                self.assertIn('HWP %s spiread_4096 ' % mhz, out)
                self.assertIn('HWP %s i2c_probe_nack_100000 ' % mhz, out)
            model = Path(d) / 'm.txt'
            subprocess.run([sys.executable, '-I', str(ROOT / 'tools' / 'esp32_hwtest24_report.py'), str(log), '--model', str(model)],
                           check=True, capture_output=True)
            rc, out, err = run('-q', '--ms', '10', '--cycle-model', model, SELFTEST / 'selftest.elf')
            self.assertNotIn('unknown cycle-model field', err)
            # HWTEST26: low CPU clocks. The stopwatch (RTC time, calibrated on the crystal) sees the divided crystal and the RC clock.
            khz = lambda c: int(re.search(r'HWL %d clk_cpu_apb_khz_x10 (\d+) (\d+)' % c, log.read_text()).group(1)) / 10.0
            for c, want in ((40, 40000), (20, 20000), (10, 10000), (8, 8000), (9, 8500)):
                self.assertAlmostEqual(khz(c) / want, 1.0, delta=0.005, msg=(c, khz(c)))
            stride = lambda c: int(re.search(r'HWT %d drom_stride (\d+)' % c, log.read_text()).group(1))
            self.assertEqual(stride(10), stride(80))                    # the flash clock follows APB, so a refill costs the same number of cycles
            # the HWTEST23 compare script reads the same combined log
            self.assertTrue(esp32_cycle_compare.derive(esp32_cycle_compare.parse(str(log)), 240))

    def test_low_clocks_rc_and_fixed_flash_options(self):
        # --rc8m-khz sets the RC fast clock (8.5 MHz +-5% on real chips); --flash-fixed keeps the flash SPI clock at the header value
        # when APB falls, X
        rc, out, err = run('-q', '--ms', '12000', '--rc8m-khz', '8200', '--flash-fixed', HWTEST_ALL / 'hwtest_all.elf')
        self.assertEqual(rc, 0, err)
        m = re.search(r'HWL 9 clk_cpu_apb_khz_x10 (\d+) (\d+)', out)
        self.assertIsNotNone(m, out[-2000:])
        self.assertAlmostEqual(int(m.group(1)) / 82000.0, 1.0, delta=0.005)
        stride = lambda c: int(re.search(r'HWT %d drom_stride (\d+)' % c, out).group(1))
        self.assertLess(stride(10), stride(80) * 0.4)

    def test_esp32fun_uartdemo_echoes_through_rom_rx(self):
        # ESP32fun (MIT, ot0tot/ESP32fun) polls the ROM uart_rx_one_char and echoes what it reads
        rc, out, err = run('-q', '--ms', '500', '--serial-in', 'hi\\n', ROOT / 'examples' / 'esp32' / 'esp32fun' / 'uartdemo.elf')
        self.assertEqual(rc, 0, err)
        self.assertIn('Count: 0\nhi\n', out)
        self.assertIn('Count: 3', out)

    def test_esp32fun_uart1_uhci_dma(self):
        # UART1 + UHCI0 linked-list DMA (ESP32fun uart_dma_*): TX descriptor out of memory, RX packet ended by the idle timer
        import zlib
        d = ROOT / 'examples' / 'esp32' / 'esp32fun'
        with tempfile.TemporaryDirectory() as t:
            tx = Path(t) / 'tx.bin'
            rc, out, err = run('-q', '--ms', '2500', '--uart1-out', tx, d / 'uart_dma_tx.elf')
            self.assertEqual(rc, 0, err)
            self.assertEqual(out.count('UART1 DMA transmission: DONE (0)'), 3, out)
            self.assertEqual(tx.read_bytes(), b'UART1 via UHCI0 and real UDMA\r\n' * 3)
            echo = Path(t) / 'echo.bin'
            rc, out, err = run('-q', '--ms', '3000', '--uart1-in', 'hello dma', '--uart1-in-ms', '500', '--uart1-out', echo, d / 'uart_dma_echo.elf')
            self.assertIn('Echoed 9 DMA bytes', out)
            self.assertEqual(echo.read_bytes(), b'hello dma')
            rc, out, err = run('-q', '--ms', '3000', '--uart1-in', 'abcdefgh', '--uart1-in-ms', '300', d / 'uart_dma_rx_ring.elf')
            self.assertIn('8 bytes, CRC32=%08x' % zlib.crc32(b'abcdefgh'), out)

    def test_esp32fun_oled_demos_draw_on_gpio_attached_ssd1306(self):
        # ESP32fun's bit-banged I2C (open-drain SDA, slave ACK) and SPI OLED demos
        d = ROOT / 'examples' / 'esp32' / 'esp32fun'
        with tempfile.TemporaryDirectory() as t:
            blank = Path(t) / 'blank.png'
            run('-q', '--ms', '1', '--oled-spi', '23,18,26,5', '--oled-out', blank, d / 'spi_oled.elf')
            rc, out, err = run('-q', '--ms', '1500', '--oled-i2c', '21,22', '--oled-out', Path(t) / 'i2c.png', d / 'i2c_oled.elf')
            self.assertEqual(rc, 0, err)
            self.assertIn('initializing i2c oled...done.', out)
            self.assertNotEqual((Path(t) / 'i2c.png').read_bytes(), blank.read_bytes())
            rc, out, err = run('-q', '--ms', '1500', '--oled-spi', '23,18,26,5', '--oled-out', Path(t) / 'spi.png', d / 'spi_oled.elf')
            self.assertEqual(rc, 0, err)
            self.assertNotEqual((Path(t) / 'spi.png').read_bytes(), blank.read_bytes())
            # no panel attached: the demo sees no ACK
            rc, out, err = run('-q', '--ms', '1500', d / 'i2c_oled.elf')
            self.assertIn('OLED initialization failed', out)

    def test_rom_direct_boot_matches_board_log(self):
        # whole-flash image with the app at 0x1000 (esptool write_flash 0x0): ROM boot log, CPU on the 40 MHz crystal.
        # Board run of the same file: hello 0 at CCOUNT 0xa73a2, then 40122941, 40038299 cycles apart.
        rc, out, err = run('-q', '--ms', '2200', ROOT / 'examples' / 'esp32' / 'esp32fun' / 'hello_flash0x0.bin')
        self.assertEqual(rc, 0, err)
        for line in ('rst:0x1 (POWERON_RESET),boot:0x13 (SPI_FAST_FLASH_BOOT)', 'mode:DIO, clock div:2', 'load:0x3fff0000,len:76',
                     'ho 0 tail 12 room 4', 'load:0x40080400,len:680', 'entry 0x40080408', 'ESP32fun esp32: startup PASS'):
            self.assertIn(line, out)
        import re
        c = [int(x, 16) for x in re.findall(r'hello \d+, cycles=([0-9a-f]{8})', out)]
        self.assertGreaterEqual(len(c), 3)
        self.assertAlmostEqual(c[0], 0xa73a2, delta=0xa73a2 * 0.02)
        self.assertAlmostEqual(c[1] - c[0], 40122941, delta=40122941 * 0.001)
        self.assertAlmostEqual(c[2] - c[1], 40038299, delta=40038299 * 0.001)

    def test_fpu_needs_cpenable(self):
        # wfr f1, a2 ; j . in IRAM, as an app image. With CPENABLE clear (the default) the FP instruction
        # raises Coprocessor0Disabled (cause 32), which the ROM vector cannot handle: the run stops.
        code = bytes([0x50, 0x12, 0xFA, 0x06, 0xFF, 0xFF])
        seg = code + b'\0' * (-len(code) % 4)
        hdr = bytes([0xE9, 1, 2, 0x20]) + (0x40080000).to_bytes(4, 'little') + bytes([0xEE, 0, 0, 0, 0, 0, 0, 0, 0, 0xFF, 0xFF, 0, 0, 0, 0, 0])
        img = hdr + (0x40080000).to_bytes(4, 'little') + len(seg).to_bytes(4, 'little') + seg
        with tempfile.TemporaryDirectory() as d:
            path = Path(d) / 'fp.bin'
            path.write_bytes(img)
            rc, out, err = run('--ms', '1', path)
            self.assertEqual(rc, 3, err)
            self.assertIn('Coprocessor0Disabled', err)
            rc, out, err = run('--ms', '1', '--cpenable', path)
            self.assertEqual(rc, 0, err)
            self.assertIn('time limit', err)

if __name__ == '__main__':
    unittest.main()
