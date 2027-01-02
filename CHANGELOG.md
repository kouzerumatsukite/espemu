# Changelog

All changes made in this repository (`kouzerumatsukite/esp-emu-gui`) compared with the
original project, [`digitake/esp8266-emulator`](https://github.com/digitake/esp8266-emulator).

- **Baseline:** upstream commit `c4c840d` ("Docs: plan for ten devices at once with a 3D view",
  2026-10-23T23:21:20Z). Everything below is on top of that commit.
- **Timestamps** are UTC, taken from git commit dates and GitHub PR merge times. Git stores some
  of the early commits in UTC+8; they are converted here.
- Newest first within each section. PRs are in `kouzerumatsukite/esp-emu-gui`.

## Unreleased

- **2027-01-02 hwtest_all v6 (HWTEST28).** New `hwtest_extra.c` with the classic-ESP32 code paths of ESP32fun that no hwtest measured: LEDC period and duty
  seen on the pad, GPIO edge to interrupt handler, I2C0 probe of an absent address at 100 and 400 kHz, RNG register, ROM SPIRead speed. No wiring needed.
  `HWT begin` says v6.


- **2026-12-31 hwtest_all v5 (HWTEST27).** New `hwtest_wired.c`: UART1 + UHCI0 DMA timing with a chip-internal pad loopback (no wire),
  pin patterns for a logic analyzer (GPIO edge spacing, SPI3 modes 0-3 at 1 and 4 MHz, marker pulses on GPIO26) and register dumps
  of UHCI0, UART1 and SPI3 for the open DMA interrupt questions. `esp32emu` now loops UART1 TX back to UART1 RX when the matrix routes
  both to the same pad. `HWT begin` says v5.


- **2026-12-31 ESP32 low CPU clocks.** `esp32emu` keeps exact kHz clocks (`XE.cpu_khz`, `apb_khz`) and carries the tick fraction, so the crystal
  divided by any `PRE_DIV_CNT` and the RC fast clock (8.5 MHz default, `--rc8m-khz`, it was 8.0) run at the right speed; the flash SPI clock follows APB
  (`--flash-fixed` turns that off, inferred until a board run). New board phase HWTEST26 (`hwtest_clocks.c`, last phase of `hwtest_all`): XTAL/1, /2, /4, /5
  and the RC clock, measured against a crystal-calibrated RTC stopwatch, with every hwtest_cycles row repeated at each clock (`HWL` lines, RC labelled 9).
  Prebuilt hwtest_all, hwtest_cycles and the 0x0 flash image rebuilt.
- **2027-01-01 HSPI reads SPI_USER1 a few clocks after the CMD store.** LovyanGFX's fill loop writes `SPI_CMD` (SPI_USR) first and the
  bit count in `SPI_USER1` right after (`SPI1CMD = SPIBUSY; SPI1U1 = u1;`), which works on real boards because the engine loads its registers
  a few APB clocks after the start. espemu read them at the store, so each window sent 96 bits (12 bytes) too few and the picture had
  missing pixels. The registers are now read 4 APB clocks later (a guess; only "after the next store, before the transfer is long gone" is
  known); the transfer still counts its time from the CMD store. An unmodified Arduino + LovyanGFX build and the Minespclone nosdk8266
  LovyanGFX shim now draw pixel-identical pictures for the same drawing code (rotations 0 to 3 and a rotation change). New test in
  `tests/peripherals.c`.
- **2026-12-31 ESP32 cost table from the real board.** `esp32emu` now has two cost tables, one for 80 MHz and one for 240 MHz,
  filled from the v4 `hwtest_all` board log and selected by the CPU clock (`name@240` lines in `--cycle-model` files; a plain name
  sets both). Not just scaled: taken branches cost 4 at 80 MHz and 7 at 240, an IRAM data load 7 vs 12, a flash refill ~322 vs
  ~965 cycles (the same ~4 us). RTC register and RTC slow memory accesses are now times (about 600 ns read, 500 ns write) instead of
  cycles. Still inferred and marked so: `fp_div_lat`, `loop_insn`, `loop_back`, the exception entry/return split, `cache_ways`,
  `rom_call`, `rom_printf_char` and all PSRAM values. Cache capacity 32 KB is confirmed by the board. Small-operand `quou` (4 cycles)
  and `flash_add` at 240 MHz (0.25 cycles) are not modelled. `tools/esp32_cycle_compare.py --model` writes both clocks.


- 2026-12-31 18:00 UTC — Claude: `hwtest_all` v4 after the real-board v3 log: `TIMG_T0UPDATE` is written with bit 31 and polled (at 240 MHz the CPU read the old latch, so `tg0_ticks_per_cycles` wrapped), linear cache probes next to the per-access ones (the board's per-access rows were flat), I2S register readbacks and a FIFO write past the 32-word threshold, TIMG alarm diagnostics. esp32emu fix: a peripheral interrupt is now delivered to the PRO CPU even when the APP CPU is the core running at that moment (it was set on the running core's state, so timing decided whether the TIMG alarm interrupt arrived).
- 2026-12-31 16:10 UTC — Claude: `esp32emu` models resets: watchdog (TIMG0/1, RTC) and software resets reboot the chip with the ROM banner and `rst:0x..` reason, `--wdt off` opts out; a timer-group reset via DPORT_PERIP_RST_EN brings back the flash-boot watchdog. Cause: the first real-board run of `hwtest_all` reset with `rst:0x7` because its TIMG0 test pulsed that reset. `hwtest_all` v2 (`HWT begin hwtest_all v2`) no longer does, and `hwtest_all_flash0x0.bin` is rebuilt.
- 2026-12-31 13:00 UTC — Claude: esp32emu profiles each core separately: with the APP CPU running, `--prof`, `--prof-lines` and `--prof-folded` also write `FILE.app`; the web ESP32 profile card gets a PRO/APP selector (`app` in `POST /api/esp32/profile`); the profile header and the run summary count the right core's instructions, and `--prof-from` no longer stalls the APP CPU while it waits.

- 2026-12-31 15:40 UTC — Claude: `examples/esp32/hwtest_all/hwtest_all_flash0x0.bin`, a merged flash image for `write_flash 0x0` (IDF v5.3.2 bootloader at 0x1000, `partitions.csv` at 0x8000, `hwtest_all.bin` at 0x10000); boots in `esp32emu`.
- 2026-12-31 08:20 UTC — Claude: ESP32 front ends: `esp8266emu --chip esp32` hands over to `esp32emu`; the web UI has an ESP32 cycle profile card backed by `POST /api/esp32/profile`; the ESP32 module and profile cards are now registered with the tiling layout (the modules card was never shown before).

- 2026-12-31 08:30 UTC — Claude: HWTEST24 (`examples/esp32/hwtest_system`, `tools/esp32_hwtest24_report.py`): bare-metal ESP32 timing firmware for a real board, run unchanged in esp32emu. Prints the chip identification (eFuse revision/package/MAC, cache and SPI flash registers), per-region load/store cost (DRAM, RTC fast/slow, ROM, DPORT, APB devices, flash cache hit), special-register and sync instruction costs, flash cache probes (line size, capacity, associativity, refill cycles, code executed from flash), SYSCALL entry/round trip, window overflow/underflow cost by call depth, CCOMPARE0/1/2 interrupt latency (levels 1/3/5) under seven kinds of interrupted work, and APP CPU contention (esp32emu has no APP CPU and prints `absent`). The report script lines board and emulator up per cost-table field and recovers cache geometry. Not run on a board yet. Test in `tests/test_esp32.py`.
- 2026-12-31 10:00 UTC — Claude: one ESP32 board firmware, `examples/esp32/hwtest_all` (HWTEST23 + 24 + new HWTEST25 in one image, rows measured twice removed): HWTEST25 times SPI3 start-to-done by clock and bit count (CPU and DMA fed), I2S0 interrupt raw bits through a CPU-FIFO transmit, ROM function calls, UART0 FIFO drain, TIMG0 rate and alarm-to-interrupt latency through the interrupt matrix. Nothing is wired. Not run on a board yet.
- ESP32 SPI2/SPI3 master, I2S0/I2S1 and linked-list DMA models with transfer timing (`src/components/esp32_*.c`), wired into esp32emu, plus `--tft-spi` to drive the TFT models from them. See docs/ESP32.md.

- 2026-12-31 08:30 UTC — Claude: ESP32 memory and cache work in `esp32emu` (`src/esp32/cache32.c`): flash cache and MMU tables per core (PRO `0x3FF10000`, APP `0x3FF12000`), DPORT cache control and region-mask registers with the exceptions the chip raises, PSRAM at `0x3F800000` through the cache (`--psram`, `--psram-mhz`, write-through or write-back), separate data-hit, RTC and ROM load costs in the cost table, instruction/data cache statistics. Unit test `tests/test_esp32_cache.c`. All new numbers are inferred until HWTEST23 runs on a board.
- 2026-12-28 05:00 UTC — Claude: add `build/esp32emu`, a classic ESP32 (Xtensa LX6, PRO CPU) runner with a cycle cost model and a cycle profiler (`src/esp32/`, `make esp32`, docs `docs/ESP32.md`). LX6 interpreter with windowed registers (overflow/underflow handlers as real code in the emulated ROM), zero-overhead loops, MUL32/DIV32, booleans, FPU; flash MMU and a 32 KiB 2-way flash cache with SPI refill timing from the image header; UART0 FIFO timing, clock registers (XTAL/PLL 80/160/240 MHz), GPIO, SPI2/SPI3 busy time; C versions of the ROM functions bare-metal images use; loads flash images with a partition table, app images and ELFs without running the bootloader. Cycle model: a scoreboard (load-use, multiply, FPU latency), branch/call/return penalties, divide cycles, cache refills, peripheral bus waits; every number in `struct x32_costs`, loadable with `--cycle-model`, all inferred. Profiler: `--prof` (per function self/inclusive/calls/CPI and stall causes), `--prof-lines`, `--prof-folded` (flame graphs), `--prof-from SYMBOL`. HWTEST23 (`examples/esp32/hwtest_cycles`) times 41 instruction classes with CCOUNT on a board and in the emulator; `tools/esp32_cycle_compare.py` turns a board log into a cycle model. `examples/esp32/selftest` checks instruction results (33 checks). `tools/esp32_elf2image.py` writes app images. Minespclone nosdk32 V64fn boots to the TFT menu at 240 MHz (with `--cpenable`: nosdk32 never enables the FPU). Not run on a board yet. Tests in `tests/test_esp32.py` (in `make test`).
- 2026-12-28 03:10 UTC (11:10 WITA) — CutieDot: optional native ESP32-family profiling runner using Espressif esp-emu v1.6.0, with independent parallel firmware runs, UART logs, I2S WAV, optional matching-ELF task/PC trace and CSV. Original ESP32Synth diagnostic loads increased with voice count (16: ~6%, 80: ~27.6%, 256: ~86.8%); virtual measurements only. Existing ESP8266 engine and browser backend unchanged.

- 2026-12-25 14:00 UTC — Claude: a pin that becomes a floating GPIO input keeps an HSPI level for a moment only if it was on its HSPI function before; since PR 90 it did so from any function. Test in `tests/peripherals.c`.
- 2026-12-25 13:00 UTC — Claude: HSPI four-line writes now reach the pins, and the pin and flash details around them follow the owner's NodeMCU v3 (issue #89, analyzer capture and serial log). (1) `SPI_FWRITE_QUAD` data appears on GPIO13, 12, 10, 9 (IO0..IO3) and the clock on GPIO14, in `--vcd`/`--gpio-csv`/`--gpio-raw` and the logic analyzer too, with the measured levels after the last bit (IO2 = `SPI_WP_REG`, IO3 high, IO1 let go). (2) `SPI_USR` clears 1.5 clocks + 24 APB clocks after four-line data instead of 6.5 clocks. (3) `GPIO_IN` reads 0 for a pin that is not on its GPIO function; opt-out `--lax-gpio-in`. (4) GPIO4 and GPIO5 output 0 on function 2. (5) The flash does not answer while GPIO9 (its HOLD input) is low and QE is clear; opt-out `--lax-flash-hold`. (6) Exported flash waveforms had GPIO9 and GPIO10 swapped: GPIO9 is IO3 (HOLD), GPIO10 is IO2 (WP). Other HSPI modes still do not drive the pins. Tests in `tests/peripherals.c` and `tests/spiflash.c`; numbers and what is not modelled in `docs/HARDWARE-VALIDATION.md`, section 5, item 13. One board only.
- 2026-12-25 03:20 UTC — Claude: add per-address line counters (`src/components/line_prof.{h,c}`). Every address has three separate counters: instructions executed there, data reads at that effective address, data writes. `--line-profile FILE` (or stdin `prof lines 1`, `prof lines dump FILE`, `prof lines reset`) writes `addr exec read write symbol` rows; with a linker `.map`/`.elf` loaded (`--symmap FILE`, or the existing `symmap` command) it also writes `FILE.sym` (stdin `prof lines syms FILE`) with exec/read/write totals per symbol, each counted address going to the nearest preceding symbol. The web Disasm tab shows `x/r/w` beside each line when *Line counters* is ticked. Off by default (one predicted branch per access). Also counts flash (PROGMEM) data reads that hit / missed the iCache per address and per symbol, and the loads/stores/misses each instruction issues. `scripts/line_profile_src.py DUMP ELF [--annotate SRC]` turns the dump into per C source line counts (needs an ELF with `-g` and an Xtensa `addr2line`). `--symmap` / `symmap` now also accept an `.elf`. Documented in the user manual, "Line counters". Limits: ROM HLE functions count one exec at their entry, accesses made inside them are not counted; the WASM JIT is bypassed while counters are on.
- 2026-12-25 02:45 UTC — Claude: Minespclone's TFT now shows upright in the web GUI's built-in examples and Cloud presets and in `examples/minespclone/README.md`. The presets used the follow window with no rotation, so every Minespclone build (Arduino, nosdk8266, nonos8266 since V64ej) showed upside down and shifted by a few pixels, while the owner's board shows them upright. The firmware's ST7735 module has its 128x128 glass at frame-memory column 2, row 31 and is mounted upside down relative to memory row 0 (the firmware's `setRotation(2)` sends MADCTL `MY|MX`), so the presets now set a fixed window at `2,31` and rotate the view 180° (`--tft-offset 2,31 --st7735-rot 2` on the CLI). The TFT model and the CLI defaults are unchanged, so existing captures stay byte-identical. `applyDisplayPreset` now also applies a preset's offsets and window mode; `tests/test_gui.py` checks the new values.
- 2026-12-25 02:30 UTC — Claude: add a simulated USB low-speed keyboard + mouse (`--usb-ls kbd|kbd+mouse`, `src/components/usb_ls.{h,c}`) on D+ GPIO15 / D- GPIO0 so firmware with a bit-banged USB host (Minespclone `usb_host.h`) can be run in the emulator. It watches the two pins, decodes NRZI/bit-stuffed SETUP/IN/OUT/DATA/ACK packets (CRC5, CRC16 checked), and answers on `ext_level[]` at event-exact ticks (3 bit times after the host's EOP). Stdin/script commands `usbkey`, `usbmouse`, `usbstat`; unit test `tests/test_usb_ls.c` (in `make test`). Checked with Minespclone V64ez and Phase 5 PR 202 (nonos8266, 160 MHz): both enumerate `046d:c534 ready: keyboard + mouse` and arrow/Enter keys move the OLED menu. Not hardware-validated: the model is written from the USB 1.1 spec, not captured from a real keyboard.
- 2026-12-23 19:40 UTC — Claude: model the owner's real-board findings from the bare-metal TFT probes (nosdk8266/nonos8266). (1) HSPI registers reset to the values the boot ROM left (measured: CLOCK 0x80003043, sysclk bit set = 80 MHz until written). (2) INFERRED, not proven: a write to HSPI CLOCK is lost (reads 0 = 80 MHz) while HSPI CTRL (0x08) is still non-zero, the ROM's 0x28b313. This reproduces every step of probes v1 and v2 on the board (v1: steps 1-4 and 7 draw, 5 and 6 fail; v2: 2, 3, 5, 6 draw, 1, 4, 7 fail; CLOCK reads 0 and 512 bits take ~6.5 us in the failing steps, 1 MHz and 13 us in the working ones); rules 'first write after reset is lost' and 'lost while CLOCK holds the ROM value' do not (v1 step 2) and were dropped. Probe v3 is predicted to draw in all 7 steps. (3) IO_MUX_CONF bit 9 no longer speeds HSPI up (board: 13.1 us for 512 bits at 40 MHz with it set); IO_MUX_CONF resets to 0x205 as read. (4) The TFT model refuses bytes at the full 80 MHz clock (board: 40 MHz fine, 80 MHz white; between not measured, so the limit is a guess); the emulator shows black where the board shows white. (5) GPIO16 reads 0 unless the pad function (0x600007A0) is 1 (measured, probe v1). tftfix2 stays blank and tftfix3 shows the menu (nosdk, nonos). Opt-outs: `--hspi-clock-lost off`, `--lax-hspi`, `--lax-gpio16`. (6) Host serial input is dropped while GPIO3's IO_MUX function is not U0RXD (board: bare-metal tftfix3, which leaves GPIO3 on GPIO after OLED detection, ignored USB keys; serialrx, which puts it back, accepted them; the emulator now does the same for nosdk and nonos), opt-out `--lax-uart-rx`. Old bundled tft_scroller needs `--lax-flash-80 --lax-hspi --lax-gpio16` (the GUI server adds them).
- 2026-12-23 17:30 UTC — Claude: flash refills at /1 (SPI0_CLOCK bit 31, 80 MHz) now return wrong words unless IO_MUX_CONF (0x60000800) bit 8 is set, like the one real ESP8266 where this was measured (99.7 % of program words wrong, first word 0 instead of 0x4000c538; with bit 8 or the Espressif sequence, right; ROM clock and 40 MHz right). The wrong values are a stand-in (zeros), only the first word was seen. An 80 MHz image header makes the ROM model set the bit. `--lax-flash-80` (and `server.py --lax-flash-80`) turn it off; the bundled tft_scroller image needs it; unit test in `tests/test_icache_spi.c`. Other boards may behave differently; one board only.
- 2026-12-23 08:00 UTC — Claude: replace the provisional block-erase and direct-command timings with the physical HWTEST22 results (64 KB block erase 195.5 ms, 125.5 ms when all-00; direct sector erase 0.6 ms under the ROM call; direct 64-byte program 67/134 us); record them in `docs/HARDWARE-VALIDATION.md`.
- 2026-12-23 07:00 UTC — Claude: time the remaining flash paths under the single `--flash-latency` switch (on by default): the ROM 64 KB block erase and direct SPI0 commands (sector/block/chip erase, page program, status write), with the status-register WIP bit held while busy and write/erase commands ignored until it clears. Values are provisional estimates; add HWTEST22 (`examples/hwtest/flash_paths_probe.c`) to measure them on hardware.
- 2026-12-23 03:00 UTC — Claude: data-aware sector erase timing from HWTEST18/20/21 (mean grows with programmed pages left in the flash; fully programmed sectors split into fast/slow groups), on by default; `--flash-latency` is now just `on` (default) or `off`, replacing `hwtest18-28`/`hwtest18-59`.
- 2026-12-23 02:40 UTC — Claude: power-on and reset RAM is now seeded pseudo-random garbage by default (native CLI and WASM), like real hardware; `--ram-fill` takes `random`, `random:SEED` or a byte.
- 2026-12-23 02:25 UTC — Claude: fix HWTEST21 firmware (uninitialized record counter crashed the real run), add `--ram-fill BYTE` to catch such bugs in the emulator, add `sr_to_mechanism_log.py` to rebuild records from a capture, and record the HWTEST21 results in `docs/HARDWARE-VALIDATION.md`.
- 2026-12-23 01:50 UTC — Claude: add HWTEST21 (`examples/hwtest/mechanism_probe.c`), a manually armed erase-timing mechanism probe (same-sector repeats, ping-pong, page-density sweep, nine erase orders), with analyzer and tests.
- 2026-12-23 01:40 UTC — Claude: record the physical HWTEST20 erase and whole-range program timing results in `docs/HARDWARE-VALIDATION.md`.
- 2026-12-23 01:15 UTC — Claude: add HWTEST20 (`examples/hwtest/erase_controls.c`), a manually armed erase-timing probe by start state, order and idle time, plus whole-range 00/FE/AA program timing, with analyzer and tests.
- 2026-12-23 00:55 UTC — Claude: time every ROM flash write (mixed data, partial pages and multi-page writes) from the HWTEST18/19 data-pattern model instead of only uniform 256-byte pages.
- 2026-12-23 00:45 UTC — Claude: record the physical HWTEST19 result (page-program time depends on data pattern only; no parity or direction effect) in `docs/HARDWARE-VALIDATION.md`; existing emulator timing constants already match.
- 2026-12-23 07:54 WITA (UTC+08:00), 23:54 UTC Dec 22 — Terra: add manually armed HWTEST19 program-timing controls with balanced page/sector patterns, per-call UART records and emulator canary checks.

- 2026-12-23 07:22 WITA (UTC+08:00), 23:22 UTC Dec 22 — Terra: add HWTEST18 28/59 ms ROM-call flash latency scenarios; native CLI defaults to 28 ms, with instant flash selectable; preserve scheduler events and deterministic power-cut tests.

- 2026-12-23 07:00 WITA (UTC+08:00), 23:00 UTC Dec 22 — CutieDot: documented Kouzy's verified physical HWTEST18 run, 8,448 decoded ROM-call pulses, UART cross-check, bimodal erase and bit-density timing; added derived pulse samples and calibration guidance. No runtime changes.

- 2026-12-23 06:49 WITA (UTC+08:00), 22:49 UTC Dec 22 — CutieDot: Web Serial flasher gains Copy, timestamped TXT download (named at last clear), per-line millisecond timestamps and a toggleable Autoscroll button. UART fragments and CRLF are preserved.

- 2026-12-22 21:20 WITA (UTC+08:00), 13:20 UTC — CutieDot: optional HWTEST18 bare-metal 1 MiB OTA erase/program/read timing probe and exact emulator canary tests; physical measurements pending. A balanced FF/FE/AA/00 bit-density variant reports 1,024 equal-sized page timings per pattern.

- 2026-12-22 20:38 WITA (UTC+08:00), 12:38 UTC — CutieDot: one-shot flash
  program/erase interruption in the ESP8266 emulator, CLI/HTTP/WASM controls,
  cold reset with retained partial data, exact stop-before-recovery image,
  and guest-firmware recovery tests. No ESP32 or electrical timing changes.

## Summary

| # | Change | Merged (UTC) |
|---|--------|--------------|
| – | Direct commits: SDL2 GUI, debugger, extended web UI, Windows startup | 2026-12-17 03:03 to 04:42 |
| 1 | WASM build, Pages deploy, Minespclone example, INITIAL_MEMORY fix | 2026-12-17 12:33 |
| 2 | ESP32 (esp-emu), virtual modules, modular SPI TFT, ST7735 BGR default | 2026-12-17 15:11 |
| 3 | Web UI: merged Live/Record Signals view | 2026-12-17 15:49 |
| 4 | ROM `_UserExceptionVector` | 2026-12-17 15:55 |
| 5 | Flash instruction cache | 2026-12-17 22:27 |
| 9 | HSPI full master | 2026-12-17 22:56 |
| 6 | SPI0 flash chip model | 2026-12-17 22:57 |
| 7 | Sigma-delta modulator | 2026-12-17 22:58 |
| 8 | I2S and SLC DMA | 2026-12-17 23:07 |
| 10 | UART timing, FIFOs, errors, flow control, autobaud | 2026-12-17 23:11 |
| 11 | RTC block, deep sleep and timer wake | 2026-12-17 23:03 |
| 17 | Split `soc.c` into per-peripheral components (refactor) | 2026-12-17 23:24 |
| 16 | Flasher: load booted ROM in WASM/Pages build | 2026-12-17 23:20 |
| 13 | Example firmware updated to Minespclone V64p | 2026-12-17 23:17 |
| 14 | AGENTS.md toolchain section, web flasher | 2026-12-17 23:18 |
| 12 | CHANGELOG.md and README screenshot showcase | 2026-12-17 23:18 |
| 18 | README: layout, web flasher, new options, updated screenshots | 2026-12-17 23:33 |
| 19 | ILI9341 `tft_scroller` example and `--tft-controller` CLI option | 2026-12-17 23:36 |
| – | README feature & usage enhancements (`99a0d43`) | 2026-12-17 23:39 |
| – | TFT `MADCTL MV` dimension handling & per-controller UI filtering (`b97ca46`) | 2026-12-17 23:59 |
| – | ILI9488 TFT controller support (`480×480` max, RGB666 default) (`c92ea91`) | 2026-12-18 00:05 |
| – | Generated code map (`docs/MAP.md`, `tools/gen_code_map.py`) & compact `AGENTS.md` (`d21e807`) | 2026-12-18 00:17 |
| 20 | iCache profiler, telemetry gating, GPIO export (`--vcd`), more displays, experimental WASM JIT, TFT `MADCTL` MX/MY | 2026-12-18 03:49 |
| 22 | Virtual 74HC595 and PCF8574/PCF8574A GPIO expanders | 2026-12-18 04:02 |
| 23 | `--icache-spi`: iCache/PROGMEM refills through the SPI0 flash chip, GPIO6-11 SPI waveform capture | 2026-12-18 04:15 |
| 24 | Expander channels in `--vcd`/`--gpio-csv`/`--gpio-raw`; bit-packed single-file `--gpio-raw` (breaking) | 2026-12-18 05:30 |
| 38 | Default reset clock: 52 MHz | 2026-12-19 03:42 |
| 37 | Sigma-delta modulator clocks at 52 MHz; hwtest10 iCache probe | 2026-12-19 03:32 |
| 36 | Sigma-delta target is unsigned (measured on real hardware) | 2026-12-18 20:01 |
| 35 | VKZ: Saleae CSV import + fix WASM header stack overflow | 2026-12-18 19:57 |
| 34 | Web UI: logic analyzer (VKZ/VCD/CSV, cursors, UART/SPI/I2C decoders) | 2026-12-18 19:46 |
| 33 | hwtest3 fixes and HSPI timing measured on real hardware | 2026-12-18 19:45 |
| 32 | Web flasher: selectable serial monitor baud rate | 2026-12-18 19:22 |
| 31 | Update web flasher to match Minespclone (compressed flash, baud picker) | 2026-12-18 18:45 |
| 30 | iCache refills use the SPI0 flash model by default (--no-icache-spi opts out) | 2026-12-18 13:03 |
| 29 | Fault on non-32-bit IRAM/flash access by default (--lax-non32 opts out) | 2026-12-18 12:30 |
| 28 | Add --strict-non32 (LoadStoreError on non-32-bit IRAM/flash access) | 2026-12-18 12:21 |
| 27 | Add bare-metal hardware test firmware (examples/hwtest) | 2026-12-18 18:42 |
| 26 | VKZ: bit-packed fallback and VKZ2 container (layout + independent chunks) | 2026-12-18 10:04 |
| 25 | Add VKZ1 waveform compression: --gpio-vkz, VKZ<->VCD tool, web converter | 2026-12-18 07:11 |

## Unreleased

- **SPI TFT keeps the whole frame memory** (`src/components/tft_spi.{c,h}`, `src/main.c`, `src/gui_sdl.c`, `gui/index.html`, `gui/esp32_worker.js`, `gui/wasm_worker.js`, `gui/server.py`, `tests/tft_spi.c`, `tests/tft_web.mjs`): all six controllers store their full GRAM (ST7735 132x162, ST7789 / ILI9341 240x320, ILI9488 / ST7796 320x480, GC9A01 240x240; `--tft-gram WxH` overrides) and MADCTL MV/MX/MY mirror across the whole memory, as in the ST7789VI datasheet (8.12). `--tft-offset X,Y` places the glass at a fixed frame-memory position like real hardware, so libraries that change the row/column start per rotation (TFT_eSPI rowstart 80 on a 240x240 ST7789) draw on screen. Without it the window follows MADCTL as before: Minespclone V64ag (nosdk8266 and Arduino) gives byte-identical TFT and OLED captures to the old model. New commands: RAMWRC `3Ch` (not on ST7735), 12-bit COLMOD `03h` (ST7735, ST7789, GC9A01, ST7796), 24-bit `07h` (ST7789), vertical scroll VSCRDEF `33h` / VSCSAD `37h` (TFA + VSA + BFA must equal the memory height; NORON / PTLON leave scroll mode), sleep `10h` / `11h` (blank), idle `38h` / `39h` (8 colours from the MSBs), partial `12h` / `13h` / `30h` (rows outside the area black). SWRESET keeps the frame memory and COLMOD (datasheet); INVON now inverts at display time. `--tft-flip x|y|xy` mirrors the glass before `--st7735-rot`; `--tft-bl PIN` with `--tft-bl-active high|low` blanks the screen unless the pin was driven active in the last 20 ms (PWM counts as lit). Power-on frame memory: `--tft-gram-init random|zero` and `--tft-gram-seed N`. Random fills the GRAM with noise that depends only on the seed and the cell, so one "unit" shows the same pattern at every power-up and another seed is another unit; a power cycle (`soc_power_on`) brings it back, an ESP reset and SWRESET keep the memory. Default: random with `--tft-offset`, zero otherwise (old captures unchanged). With noise on, Minespclone's Arduino build at `--tft-offset 2,31` still gives the same capture, so it draws every cell of its glass. The same options are in the SDL2 Module menu and the web UI; the ESP32 web worker uses the same model.

- **SPI0_CLOCK sets the flash clock** (`src/components/spi0_flash.c`, `icache.c`, `soc.c`, `tests/test_icache_spi.c`): once the guest writes SPI0 `SPI_CLOCK` (0x60000218) the iCache/PROGMEM refill time and the GPIO6-11 waveform timing use it: bit 31 = APB/1 (80 MHz), else (CLKDIV_PRE+1)*(CLKCNT_N+1), e.g. 0x1001 = /2 (40 MHz), 0x3003 = /4 (20 MHz). Before the first write the divider the boot ROM left in `SPI_CTRL` still applies. Minespclone bare-metal builds (`FLASH_MHZ` 80/40/20) now stall 1.9 / 3.8 / 7.6 us per refill.

## Commit log, PRs 25 to 38 (2026-12-18 to 2026-12-19)

Every non-merge commit, newest first within each PR; times are UTC commit times.

### PR #38: Default reset clock: 52 MHz (merged 2026-12-19T03:42:39Z)
Branch `claude/project-thread-jy5re1`.
- `af9572d` 2026-12-19T03:38:56Z: watchdog_check: pin the synthetic scenario to an 80 MHz reset clock
- `e3372da` 2026-12-19T03:36:43Z: Default reset clock is the real 52 MHz; --reset-clock 80 for images that expect it preset

### PR #37: Sigma-delta modulator clocks at 52 MHz; hwtest10 iCache probe (merged 2026-12-19T03:32:34Z)
Branch `claude/project-thread-jy5re1`.
- `bb1f71a` 2026-12-19T03:26:00Z: Model CPU/APB clock tree: 52 MHz reset clock and PLL steps (52..346 MHz)
- `1a2fd75` 2026-12-19T03:01:13Z: Flash refill default: header-40m bare image runs the flash at APB/4 (20 MHz at APB 80), measured at 52 and 80 MHz APB
- `cc17382` 2026-12-19T01:49:07Z: iCache: a hit no longer updates the replacement way (FIFO/alternate-way), as measured on real hardware (hwtest10, hwtest15)
- `d7d6c10` 2026-12-19T00:53:27Z: Add --flash-mhz: override the image header's flash clock (real NodeMCU: 40m DIO image refilled a 32 B line in 7.58 us = ~20 MHz)
- `e4c01b8` 2026-12-19T00:47:07Z: hwtest15: iCache capacity and associativity probe
- `b8aa947` 2026-12-19T00:10:23Z: hwtest: restore 80 MHz before software_reset (PLL state survives it, board hung after the 320 MHz step); 320 MHz step has APB 160 (measured)
- `c2af963` 2026-12-18T22:25:55Z: tests: sigma-delta timing back to 80 MHz APB
- `7f19d3e` 2026-12-18T22:25:35Z: hwtest13/14: sigma-delta matrix and clock sweep; images 9-12 now run at the build's CPU clock; sigma-delta clock back to APB 80 MHz in the emulator (52 MHz only seen with the CPU at the reset clock)
- `14944b1` 2026-12-18T20:09:36Z: hwtest11/12: I2S TX from CPU FIFO and from SLC DMA
- `f6b67bc` 2026-12-18T20:06:58Z: Sigma-delta modulator clocks at 52 MHz, not the CPU PLL (measured with hwtest9); hwtest10 iCache probe

### PR #36: Sigma-delta target is unsigned (measured on real hardware) (merged 2026-12-18T20:01:02Z)
Branch `claude/project-thread-jy5re1`.
- `4fcbf0e` 2026-12-18T20:00:47Z: hwtest9: slow sigma-delta sweep (prescaler 255..0, several targets)
- `01c46ad` 2026-12-18T19:57:14Z: Sigma-delta: target is unsigned (density target/256), as measured on a real chip

### PR #35: VKZ: Saleae CSV import + fix WASM header stack overflow (merged 2026-12-18T19:57:24Z)
Branch `claude/project-thread-4t6a86`.
- `08486b1` 2026-12-18T19:56:26Z: VKZ: Saleae Logic CSV import (CLI fromcsv, web converter) and fix VKZ2 header stack overflow in WASM

### PR #34: Web UI: logic analyzer (VKZ/VCD/CSV, cursors, UART/SPI/I2C decoders) (merged 2026-12-18T19:46:04Z)
Branch `claude/project-thread-uovami`.
- `ac2f71e` 2026-12-18T19:41:05Z: Web UI: logic analyzer page (VKZ/VCD/CSV/RAW, zoom, cursors, UART/SPI/I2C decoders) with Signals hand-off

### PR #33: hwtest3 fixes and HSPI timing measured on real hardware (merged 2026-12-18T19:45:44Z)
Branch `claude/project-thread-jy5re1`.
- `f5e4c30` 2026-12-18T19:43:38Z: HSPI: measured timing (CS setup, 6.5 clocks of trailing busy) and MISO phase after DOUTDIN
- `60888ab` 2026-12-18T19:29:35Z: hwtest3: valid HSPI clock fields (N <= 64) and a transfer timeout so the test cannot hang

### PR #32: Web flasher: selectable serial monitor baud rate (merged 2026-12-18T19:22:24Z)
Branch `claude/project-thread-qc0b0h`.
- `849ef83` 2026-12-18T18:55:43Z: Web flasher: selectable serial monitor baud rate (incl. 74880, up to 3M, custom)

### PR #31: Update web flasher to match Minespclone (compressed flash, baud picker) (merged 2026-12-18T18:45:37Z)
Branch `claude/project-thread-qc0b0h`.
- `ba94f81` 2026-12-18T18:43:53Z: Web flasher: port Minespclone compressed flashing (esptool stub), baud picker; keep emulator ROM loading

### PR #30: iCache refills use the SPI0 flash model by default (--no-icache-spi opts out) (merged 2026-12-18T13:03:08Z)
Branch `claude/icache-spi-default`.
- `c53dec7` 2026-12-18T12:37:43Z: Route iCache refills through the SPI0 flash model by default; --no-icache-spi opts out

### PR #29: Fault on non-32-bit IRAM/flash access by default (--lax-non32 opts out) (merged 2026-12-18T12:30:48Z)
Branch `claude/strict-non32-default`.
- `9982261` 2026-12-18T12:30:08Z: Fault on non-32-bit IRAM/flash access by default; --lax-non32 opts out

### PR #28: Add --strict-non32 (LoadStoreError on non-32-bit IRAM/flash access) (merged 2026-12-18T12:21:19Z)
Branch `claude/strict-non32`.
- `1a352e8` 2026-12-18T12:01:19Z: Add --strict-non32: LoadStoreError (EXCCAUSE 3) on 8/16-bit IRAM/flash access

### PR #27: Add bare-metal hardware test firmware (examples/hwtest) (merged 2026-12-18T18:42:54Z)
Branch `claude/project-thread-jy5re1`.
- `77c147d` 2026-12-18T11:08:15Z: hwtest: stress sweep image (4 safe rounds, then ramp 52..320 MHz)
- `aa3df41` 2026-12-18T11:01:20Z: hwtest: clock sweep image (52/80/160 MHz); emulator: soc_reset restores the 80 MHz CPU clock
- `fd054c6` 2026-12-18T10:38:15Z: hwtest: hwtest0 image runs all tests in sequence
- `9e9995c` 2026-12-18T10:26:53Z: hwtest: README wording
- `b3a0dc3` 2026-12-18T10:26:47Z: hwtest: MHZ=52 build without PLL setup
- `228fb8a` 2026-12-18T10:20:36Z: examples/hwtest: bare-metal hardware test firmware (GPIO, UART, HSPI, sigma-delta, timers, iCache)

### PR #26: VKZ: bit-packed fallback and VKZ2 container (layout + independent chunks) (merged 2026-12-18T10:04:32Z)
Branch `claude/project-thread-4t6a86`.
- `fca335d` 2026-12-18T09:56:14Z: VKZ2 header flags: per-chunk CRC32 (bit 1), initial levels (bit 2), TLV extension block (bit 3)
- `35db1ca` 2026-12-18T09:43:34Z: VKZ2: flag bit 0 selects per-chunk reset (default) or carry-over state (--no-reset / --gpio-vkz-noreset)
- `b64bbbe` 2026-12-18T09:28:25Z: VKZ2: reserve flags byte at 11, channel IDs from 12
- `e564e5f` 2026-12-18T08:45:29Z: VKZ2: layout byte + independent chunks; per-channel 8-sample symbols by default
- `f1d9503` 2026-12-18T07:32:43Z: vkz: bit-packed block fallback (10111111) so incompressible data costs ~raw size

### PR #25: Add VKZ1 waveform compression: --gpio-vkz, VKZ<->VCD tool, web converter (merged 2026-12-18T07:11:27Z)
Branch `claude/project-thread-4t6a86`.
- `98c6139` 2026-12-18T07:02:43Z: VKZ1: chunked streaming (--gpio-vkz-chunk), VKZ<->VCD conversion CLI, WASM build and web UI export/convert
- `37cc175` 2026-12-18T06:50:30Z: vkz: chunked-encoding experiment (--chunk N, --indep)
- `22fed52` 2026-12-18T06:48:49Z: vkz: slot-0 run ops (0000xxxx, 0001xxxx+VLQ), 001xxxxx slot pick, 32 slots
- `13d0722` 2026-12-18T06:41:58Z: vkz: REPS (slot count) overridable with -DREPS for experiments
- `47b6db1` 2026-12-18T06:35:20Z: vkz: drop XOR delta, symbols are absolute frames
- `4abfc2c` 2026-12-18T06:26:22Z: Add --gpio-vkz (VKZ1 export) and --gpio-pins used; move codec to src/components/vkz
- `b1a9da3` 2026-12-18T06:20:04Z: vkz: back to 64-slot 00XXXXXX reuse
- `1b5463e` 2026-12-18T06:17:19Z: vkz: 16-slot reuse (0000XXXX) and 0010nnnn short-match stream
- `4986855` 2026-12-18T06:12:42Z: vkz: symbols are XOR deltas between frames
- `d687e5e` 2026-12-18T06:11:08Z: vkz: 00XXXXXX reuses one of last 64 (len,dist) pairs
- `3660956` 2026-12-18T06:08:07Z: tools/vkz: VKZ1 prototype encoder/decoder


PRs 19 to 24 are described by feature in the sections below; for PRs 25 onward this log is per commit.

## Peripheral and emulator-core changes

### PR #24: Expander channels in GPIO exports, bit-packed `--gpio-raw` (merged 2026-12-18T05:30:30Z)
Branch `claude/project-thread-huh3mq`, commits 13fd6e6, 507b9ea (2026-12-18T05:22Z), 55e219b (05:26:21Z).
- **GPIO Expander VCD/CSV/Raw Recording & Zero-Waste Bit-Packed `--gpio-raw`** (`src/components/gpio_export.{h,c}`, `src/components/gpio_expander.c`, `src/main.c`, `tests/test_gpio_expander.c`, `docs/USER-MANUAL.md`): added `hc595` (`Q0–Q31`, `OE`) and `pcf8574` (`P0–P7`) channels to `--vcd`, `--gpio-csv`, and `--gpio-raw` whenever enabled, and revised `--gpio-raw` to a single-file bit-packed format (**1 byte per 8 samples per channel**, LSB-first, zero wasted bits for any channel count `1–58`, replacing the earlier 1B/2B + `.gpio16` sidecar layout).
- **Breaking:** `--gpio-raw` no longer writes the 1B/2B + `.gpio16` layout described under PR #20; readers must use the bit-packed format.
- `tests/test_gpio_expander.c` wired into `make test`; `docs/MAP.md` regenerated.

### PR #23: `--icache-spi` flash SPI emulation for iCache refills (merged 2026-12-18T04:15:15Z)
Branch `claude/project-thread-huh3mq`, commit bcd7ba8 (2026-12-18T04:12:42Z).
- **Optional SPI0 iCache & `PROGMEM` Transfer Emulation (`--icache-spi`)** (`src/components/icache.c`, `src/components/spi0_flash.{h,c}`, `src/emu.h`, `src/main.c`, `tests/test_icache_spi.c`, `docs/USER-MANUAL.md`): routes 32-byte instruction-fetch and `PROGMEM` data cache refills through `flash_chip_xfer()` using the active `SPI0_CTRL_REG` mode/lanes/dummy clocks (enforcing `strict_qe` and Deep Power-Down on cache refills), tracks `spi_xfers`/`data_spi_xfers`/`spi_bytes` in `--report`, supports runtime `icache_spi 0|1`, and synthesizes bit-level `GPIO6–11` (`CLK`, `IO0–IO3`, `CS0#`) SPI0 waveforms into `--vcd`/`--gpio-csv`/`--gpio-raw` whenever `GPIO6–11` are monitored.
- `tests/test_icache_spi.c` wired into `make test`; `--report` gains `spi_emu`, `spi_xfers`, `data_spi_xfers`, `spi_bytes`.

### PR #22: Virtual 74HC595 and PCF8574 GPIO expanders (merged 2026-12-18T04:02:49Z)
Branch `claude/project-thread-vp6m1w`, commit 7aa60a7 (2026-12-18T04:00:02Z).
- **Virtual GPIO Expanders — 74HC595 & PCF8574/PCF8574A** (`src/components/gpio_expander.{h,c}`, `src/components/gpio.c`, `src/components/hspi.c`, `src/main.c`, `tests/test_gpio_expander.c`, `docs/USER-MANUAL.md`): added optional SPI/bit-bang **74HC595** shift registers (`1–4` daisy-chained chips = `8–32` extra outputs, `spi` bit-bang or `hspi` hardware bus, optional active-low `OE`) and I²C **PCF8574 / PCF8574A** 8-bit quasi-bidirectional GPIO expanders (full I²C START/STOP/ACK, write latch, external input pull-down via `pcf_in`, and bit-level I²C read-back), with CLI flags (`--hc595*`, `--pcf8574*`), stdin commands (`hc595`, `pcf8574`, `pcf_in`, `extgpio_snap`), NDJSON `extgpio` events, unit tests, live **GPIO Expanders** card in the Web UI (`gui/index.html`, `gui/wasm_worker.js`, `gui/server.py` — 74HC595 LED strip + clickable PCF8574 P0–P7 pull-down buttons), SDL2 GUI Modules menu + Board tab live LEDs/buttons (`src/gui_sdl.c`), and zero overhead when disabled.
- Web UI card, SDL menu/Board tab, `extgpio` NDJSON events and stdin commands; unit test `tests/test_gpio_expander.c` (not yet part of `make test`).

### PR #20: iCache profiler, telemetry gating, GPIO export, more displays, WASM JIT, TFT MADCTL MX/MY (merged 2026-12-18T03:49:36Z)
Branch `claude/project-thread-6bbibp`, commit 9c8e9b5 (2026-12-18T03:18:04Z).
- **TFT `MADCTL` MX (`0x40`) / MY (`0x80`) mirroring** is applied at write time in `src/components/tft_spi.c`, closing the known limitation noted in PR #19.
- **Optional iCache call-stack profiler** (`src/components/icache_prof.{h,c}`, hooked in `src/components/icache.c` and `src/cpu.c`):
  64-deep shadow call stack with recursion-deduped peak→root flash cache hit/miss propagation,
  24-bucket hit/miss histograms, zero-overhead fast-path skip when inactive (`prof cpu|icache 0|1`, `prof reset`).
- **Lean-when-off telemetry gating** (`src/main.c`, `gui/index.html`, `gui/wasm_worker.js`, `gui/server.py`):
  added `watch pins|serial|buzz|net|all 0|1` gating `emit_pins()`, `pin_edge()`/`flush_edges()`,
  `flush_uart()`, `emit_buzzers()`, and `emit_net()`. Web UI binds `watch` automatically to section
  show/hide and collapse state; SDL `--gui` defaults all `watch_*` flags to off and skips periodic stdout JSON.
- **Additional display controllers & resolutions**:
  added `GC9A01` (`240×240` round IPS) and `ST7796` (`320×480`) SPI TFT controllers plus `240×280`,
  `280×240`, and `480×480` resolutions; added `SH1106` (132-column RAM with 2 px column offset) and
  `SSD1309` OLED controllers plus `64×32` and `72×40` resolutions across core C, CLI, SDL menu, Web UI,
  `wasm_worker.js`, `esp32_worker.js`, and `server.py`.
- **SDL2 GUI parity** (`src/gui_sdl.c`): Tab 5 (`Prf`) CPU/iCache mode toggle, `%`/`#` unit toggle,
  and per-row stacked hit/miss histogram bars; Modules menu now includes TFT/OLED controller selectors
  and full resolution lists.
- **Experimental WebAssembly Dynamic JIT (Modes 0–3) & Benchmarks** (`gui/wasm_jit.js`, `src/components/wasm_jit_bridge.{h,c}`, `tests/wasm_jit_test.mjs`, `docs/BENCHMARKS.md`):
  standalone, zero-dependency Xtensa LX106 → WebAssembly binary JIT sharing linear `WebAssembly.Memory` and `WebAssembly.Table`
  (`EM_JS` `wasm_jit_export_runtime()` + `-sALLOW_TABLE_GROWTH=1`), featuring 4 modes in Web UI (`#wasmJitMode`: Off / Safe (iCache) / Fast Flash / Superblock (In-WASM)):
  - **Modes 1–2 (Basic Blocks):** cached typed-array views, MRU slot, multi-block chaining, C-side pre-filtering, inline DRAM bounds/alignment checks with MMIO side-exits, and IRAM epoch invalidation.
  - **Mode 3 (In-WASM Superblocks via `call_indirect`):** compiles reachable CFG superblocks (up to 48 blocks in `[-128, +512]`, inlining small `a0`-preserving leaf `CALL0` callees via a fast in-WASM `L_RET_BLK` return) into a single WASM `loop` + `br_table` with a shared epilogue, caches used guest registers `a0..a15` in WASM locals, handles inline DRAM + FlashMap read-only loads plus `MUL16U`/`MUL16S`/`SEXT`, and dispatches directly from C via a 4,096-entry direct-mapped `WebAssembly.Table` cache with zero JS crossings on hit (9.2× faster than Mode 2 and 96.4% JIT coverage on Minespclone V64p; 2,277.6 MIPS / 14.2× RT on compute loops).
  - Includes Node.js unit tests (`tests/wasm_jit_test.mjs`) and full real-firmware + microbenchmark analysis in `docs/BENCHMARKS.md`.
- **CLI GPIO / Logic Analyzer Export & Pin Filtering** (`src/components/gpio_export.{h,c}`, `src/main.c`, `docs/USER-MANUAL.md`): added streaming `--vcd FILE` (IEEE 1364 VCD at `1ns` timescale for PulseView/GTKWave/Surfer), `--gpio-csv FILE` (`tick,time_ns,time_us,pin,level,mode`), `--gpio-raw FILE` (uniform raw binary samples: packed 1B `uint8_t` for `1–8` pins, packed 2B LE `uint16_t` for `9–16` pins, and for all `17` pins `2B` `GPIO0–15` + companion `FILE.gpio16` at 8 samples/byte LSB-first for RTC `GPIO16`), `--gpio-rate HZ` (up to `160M`, with `k`/`M`/`Hz` suffixes, uniform raw rate + optional VCD/CSV downsampling), and `--gpio-pins LIST` (comma-separated pins/ranges such as `2,4,5` or `12-15` or `all`, plus runtime stdin command `gpio_pins <LIST|all>`) filtering all file exports and stdout NDJSON `edges`. Works with `--quiet` and has zero overhead when off.
- **CLI help completeness** (`src/main.c`): documented all previously unlisted CLI flags (including `--vcd`, `--gpio-csv`, `--gpio-pins`),
  added `-h`/`--help` (exit `0` to `stdout`), `--ssd1306-controller`, and updated `--tft-controller`.

### ILI9488 TFT controller support (`c92ea91`, 2026-12-18T00:05:25Z)
- Raised SPI TFT framebuffer ceiling to `480×480` (`TFT_MAX_W`/`TFT_MAX_H`) and added `TFT_CTRL_ILI9488`
  with default 18-bit RGB666 (`COLMOD 0x06`, overridable via `0x3A`) and `320×480`/`480×320` presets
  across `src/components/tft_spi.{h,c}`, `gui/index.html`, `gui/wasm_worker.js`, and `gui/esp32_worker.js`.

### Honor `MADCTL MV` in TFT dimensions (`b97ca46`, 2026-12-17T23:59:00Z)
- Updated `src/components/tft_spi.c` so `MADCTL` bit `MV` (`0x20`) swaps logical width/height and
  X/Y panel offsets, allowing landscape writes on portrait panels (e.g. `240×320` → `320×240`).
- Filtered `#stRes` and `#stVariant` dropdowns per selected TFT controller in `gui/index.html`.

### PR #11: RTC block, deep sleep and timer wake (merged 2026-12-17T23:03:34Z)
Branch `claude/project-thread-f40yh5`, opened 2026-12-17T22:44:36Z.
- Replaces the fake RTC counter and wake-status stub with an emulation of the RTC block
  (`0x60000700`): free-running ~150 kHz `RTC_COUNTER`, `RTC_CALIB_VALUE`, `SLP_VAL` match
  with `INT_ST`/`INT_ENA`/`INT_CLR` and IRQ 3.
- Deep sleep: RAM and peripherals are lost, RTC memory and registers survive; wake at `SLP_VAL`
  reboots with reset reason 2. `deepSleep(0)` or `--gpio16-rst off` sleeps until a reset.
  New `{"t":"sleep",...}` event. Modem/light sleep stays a no-op.
- New `tests/rtc.c`.

### PR #10: UART timing, FIFOs, errors, flow control, autobaud (merged 2026-12-17T23:11:05Z)
Branch `claude/project-thread-ty577d`, opened 2026-12-17T22:41:26Z.
- 128-byte TX/RX FIFOs with frame-accurate timing, threshold/timeout/overflow interrupts.
- Parity, frame, break and baud-mismatch errors; loopback (TXD-RXD, RTS-CTS, DTR-DSR);
  line inversion; `TXD_BRK`; CTS/RTS flow control; autobaud measurement.
- New stdin commands `rxe`, `uartbrk`, `uartline`, `uartcts`, `uartdsr`; API additions in `emu.h`.

### PR #8: I2S and SLC DMA (merged 2026-12-17T23:07:49Z)
Branch `claude/project-thread-fy3b6g`, opened 2026-12-17T22:37:57Z.
- New `src/components/i2s_slc.c`: I2S (`0x60000E00`) with 128-word FIFOs, timing from
  `CLKM_DIV`/`BCK_DIV`/`BITS_MOD`, FIFO interrupts; SLC DMA (`0x60000B00`) RX/TX descriptor chains
  with owner/eof write-back and error interrupts.
- `--i2s-out FILE` / `--i2s-in FILE` CLI options; `i2s_tx_sink` / `i2s_rx_source` taps.
- New `tests/i2s_slc.c`.

### PR #7: Sigma-delta modulator (merged 2026-12-17T22:58:49Z)
Commits 52af93f (22:35:40Z), merge-of-main 92179d2 (22:58:27Z).
- Emulates the ESP8266 sigma-delta modulator in `soc.c`; wired into the SDL GUI and web UI
  (`gui_sdl.c`, `gui/index.html`, `main.c`, `emu.h`); tests added in `tests/peripherals.c`.

### PR #6: SPI0 flash chip model (merged 2026-12-17T22:57:19Z)
Commit be43651 (2026-12-17T22:35:37Z).
- New `src/components/spi_flash_chip.[ch]`: command set, status/QE/WEL bits, QIO/QOUT/DIO/DOUT
  read modes, USR command path; `soc.c`/`rom.c` use it. New `tests/spiflash.c`.

### PR #9: HSPI full master (merged 2026-12-17T22:56:19Z)
Commit c58f183 (2026-12-17T22:38:03Z).
- HSPI master emulation: MISO, `DOUTDIN` duplex, address/dummy phases, dual/quad modes and
  clock timing. 72 new test lines in `tests/peripherals.c`.

### PR #5: Flash instruction cache (merged 2026-12-17T22:27:36Z)
Commit 8ce0b02 (2026-12-17T22:25:37Z).
- Emulates the flash instruction cache (`soc.c`, `cpu.c`, `rom.c`, `emu.h`, `main.c`);
  new `tests/icache.c`; docs (`ARCHITECTURE.md`, `STATUS.md`, `USER-MANUAL.md`, `README.md`, `AGENTS.md`) updated.

### PR #4: ROM `_UserExceptionVector` (merged 2026-12-17T15:55:09Z)
Commit 6444c36 (2026-12-17T15:53:24Z).
- `src/rom.c`: implements `_UserExceptionVector` (`0x40000050`) so bare-metal interrupt
  handlers work.

## Refactor

### PR #17: Split `soc.c` into per-peripheral components (merged 2026-12-17T23:24:33Z)
Commits 95ff684, f0e525c (2026-12-17T23:22:11Z).
- `src/soc.c` (about 2,770 to 360 lines) keeps the memory map, `peri_read`/`peri_write` dispatch, scheduler and reset.
  Each peripheral now lives in `src/components/`: `uart`, `gpio`, `rtc`, `timers`, `watchdog`, `spi0_flash`, `hspi`,
  `ssd1306`, `png_writer`, `dport_mac`, `icache`, `buzzer`, `logic_analyzer`. Shared arrays in `src/soc_internal.h`.
- No behaviour change: Minespclone framebuffer, `--report` and UART log are byte-identical to the previous main.

## Examples and tooling

### Generated code map for agents (`d21e807`, 2026-12-18T00:17:08Z)
- Added `tools/gen_code_map.py` and generated `docs/MAP.md` (file & symbol index with line ranges
  and SHA-256 fingerprint) and trimmed `AGENTS.md` to a concise ruleset for low-token navigation.

### README enhancements (`99a0d43`, 2026-12-17T23:39:08Z)
- Expanded `README.md` with updated feature descriptions, build options, and usage instructions.

### PR #19: ILI9341 `tft_scroller` example and `--tft-controller` option (merged 2026-12-17T23:36:06Z)
Branch `claude/project-thread-hp2qux` (`bdeab80`, commit `e94e904`).
- Added `examples/tft_scroller` demo targeting ILI9341 SPI TFT and added `--tft-controller` CLI option.

### PR #18: README layout, web flasher, new options, updated screenshots (merged 2026-12-17T23:33:47Z)
Branch `claude/project-thread-nety9p` (`99e9cf2`, commits `49703c1`, `c09a74e`, `3a3bf71`).
- Updated `README.md` for the tiling web UI, web flasher, new CLI options, and refreshed SDL/Web UI screenshots.

### PR #16: Flasher loads the booted ROM in the WASM/Pages build (merged 2026-12-17T23:20:53Z)
Commit e982a5b (2026-12-17T23:19:35Z).
- In WASM mode `gui/index.html` stores the booted .bin in IndexedDB; `gui/flasher.html` offers it as "Load ROM from emulator" when no local server ROM exists.

### PR #14: AGENTS.md toolchain section and web flasher (merged 2026-12-17T23:18:15Z)
Commit f506c5b (2026-12-17T23:17:52Z).
- `AGENTS.md`: toolchain hints section.
- New `gui/flasher.html` web flasher with "Load ROM from emulator"; linked from `gui/index.html`,
  served by `gui/server.py`; Makefile adjusted.

### PR #13: Example firmware updated to Minespclone V64p (merged 2026-12-17T23:17:45Z)
Commit 91fe59d (2026-12-17T23:12:10Z).
- `examples/minespclone/minespclone_nonos.bin` replaced (Minespclone build 799902e, 678,432 to 444,708 bytes).

### PR #12: Documentation (merged 2026-12-17T23:18:33Z)
- This `CHANGELOG.md`, and a README Screenshot Showcase plus peripheral summary with images in `docs/images/showcase/`.

## Web UI and platform changes

### PR #3: Merged Live/Record Signals view (merged 2026-12-17T15:49:09Z)
Commit 116a4cf (2026-12-17T15:38:36Z).
- `gui/index.html`: the Signals and Logic Analyzer views are merged into one view with Live and
  Record modes. README updated.

### PR #2: ESP32, virtual modules, modular SPI TFT, ST7735 BGR (merged 2026-12-17T15:11:24Z)
Commits d967f37 (2026-12-17T15:03:24Z), 40c9d8c (2026-12-17T15:07:29Z).
- Adds ESP32 support through `esp-emu` (`gui/esp32_worker.js`, `scripts/fetch_esp_emu.sh`).
- Virtual modules in the web UI.
- New modular TFT code `src/components/tft_spi.[ch]`, moved out of `soc.c`.
- ST7735 now defaults to a BGR panel so firmware that sets MADCTL BGR renders correctly.
- Pages workflow and Makefile adjusted.

### PR #1: WASM build, Pages deploy, Minespclone (merged 2026-12-17T12:33:53Z)
Commits c92cdc2 (2026-12-17T12:29:45Z), 1b6c361 (2026-12-17T12:31:10Z).
- WASM build of the emulator, `gui/wasm_worker.js`, `.github/workflows/wasm-pages.yml`
  (GitHub Pages deploy), Makefile targets, `gui/server.py` changes.
- Adds `examples/minespclone/` firmware image and README.
- Fixes WASM `INITIAL_MEMORY` page alignment.

## Direct commits to `main` (before PRs)

- **946c5d2, 2026-12-17T04:42:44Z: Enable native Windows GUI startup.** SDL GUI and web
  dashboard start without a firmware image; firmware browsing and path entry in the native GUI;
  native Windows emulator detection in `gui/server.py` and `run-gui.ps1`; GUI keeps running
  when stdin closes.
- **60c5d5a, 2026-12-17T04:35:55Z: Add extended ESP8266 GUI and peripheral support.** ST7735 and
  SSD1306 displays, buzzer and pushbutton, serial keyboard and mouse input, 8-channel logic
  analyzer in the web UI; board and serial-console tabs in the SDL2 debugger; docs
  (`AGENTS.md`, README sections, screenshots in `docs/images/`).
- **9618ede, 2026-12-17T03:03:14Z: Add SDL2 GUI and ESP8266 debugging tools.** New
  `src/gui_sdl.c` (interactive TFT/OLED, firmware controls, debugger with breakpoints, memory
  inspection, profiling, logic analysis), large `main.c`/`soc.c` extensions, virtual buzzer and
  input modules, `build-win.bat`, Makefile updates.
