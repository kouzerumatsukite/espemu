#!/usr/bin/env python3
"""Run HWTEST19 on disposable emulator flash; never accesses real hardware."""
import argparse
import pathlib
import tempfile
from analyze_program_controls import parse
from test_flash_latency import run, pulse_groups

BASE, SIZE = 0x100000, 0x400000
STRIDE, SECTOR = 0x11000, 0x1000


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument('--emu', type=pathlib.Path, default=pathlib.Path('build/esp8266emu'))
    p.add_argument('--images', type=pathlib.Path, default=pathlib.Path('examples/hwtest/out-program-controls'))
    p.add_argument('--mhz', type=int, choices=(80, 160), default=160)
    args = p.parse_args()
    with tempfile.TemporaryDirectory(prefix='hwtest19-') as tmp:
        d = pathlib.Path(tmp)
        script = d / 'arm.txt'
        script.write_text('100 in 12 0\n200 in 12 -1\n')
        for freq in ('40m', '80m'):
            binary = (args.images / f'hwtest19-program-controls-{args.mhz}mhz-{freq}.bin').read_bytes()
            initial = bytearray((i * 37 + 13) & 255 for i in range(SIZE))
            initial[:len(binary)] = binary
            src, out, uart, pins = (d / n for n in ('flash.bin', 'out.bin', 'uart.txt', 'pins.csv'))
            src.write_bytes(initial)
            out.unlink(missing_ok=True)
            log = run(args.emu, src, out, uart, script, pins, seconds=25)
            mhz, rows = parse(log)
            assert mhz == args.mhz and len(rows) == 2048
            assert pulse_groups(pins) == [[1, 256]] * 8, pulse_groups(pins)
            actual = out.read_bytes()
            assert len(actual) == SIZE
            expected = bytearray(initial)
            words = (0xff, 0xfe, 0xaa, 0)
            for i in range(256):
                want = words[((i % 16) + (i // 16) + 7) & 3]
                addr = BASE + (i // 16) * STRIDE + (i % 16) * 256
                expected[addr:addr + 256] = bytes([want]) * 256
            assert actual == expected, 'flash differs from expected data or outside-sector canaries'
            print(freq, 'PASS: 2048 records and pulses, verified data, full-range canaries')
        for name, other, arm, expected in (
            ('no-arm', (), None, 'Arm: momentarily'),
            ('wrong-id', ('--flash-id', '0x1540ef'), script, 'FAIL requires JEDEC 4 MiB flash'),
        ):
            out.unlink(missing_ok=True)
            log = run(args.emu, src, out, uart, arm, other=other, seconds=0.5)
            assert expected in log and not out.exists(), name
            print(name, 'PASS: no flash mutation')


if __name__ == '__main__':
    main()
