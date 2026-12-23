# Hardware test firmware (bare metal, no SDK)

Small images (numbered 0 to 17, see the table) for comparing a real ESP8266 with the emulator on a logic analyzer. Build with `./build.sh`
(needs `gcc-xtensa-lx106 binutils-xtensa-lx106 esptool`); images land in `out/hwtestN.bin`, flash each at **0x0**:
`esptool write_flash 0x0 hwtestN.bin` (DIO, 40 MHz, 4 MB header). Each image repeats its test forever with a 20 ms gap.

Run the emulator with `--reset-clock 80` to start at 80 MHz instead of the real 52 MHz boot clock; the PLL writes and DPORT x2 bit then move CPU/APB through all measured steps (52, 80, 115, 160, 173, 231, 320 MHz; see src/components/clock.c).

All images default to 80 MHz CPU / APB (the PLL writes from cnlohr/nosdk8266). `MHZ=52 ./build.sh` (or `MHZ=160`) builds the lower-clock set into `out-52/` without touching the PLL (the chip's reset clock; UART/SPI dividers assume APB = CPU = 52 MHz, as nosdk8266 does). The
calibration pulse (80000 CPU cycles, or 52000 in the 52 MHz build), a 0.5 ms low gap, then GPIO5 stays high for the test body. Trigger on the
rising edge after the gap. The 1 ms pulse tells you the real CPU clock, so a wrong PLL setup is visible at once.

| N | Test | Pins to capture | Min. sample rate |
|---|------|-----------------|------------------|
| 1 | GPIO timing: 100/10/1 us square waves, back-to-back writes, 5-bit counter | 4, 5, 12-15 | 24 MHz |
| 2 | UART0 (GPIO1) and UART1 (GPIO2): 115200/9600/4800, 8N1, 8E1, 8O1, 8N2, 7N1, 5N1, inverted TXD, 2 ms break | 1, 2, 5 | 2 MHz (decode 9600 at 1 MHz) |
| 3 | HSPI: GPIO14 CLK, 13 MOSI, 12 MISO, 15 CS; 100 kHz-20 MHz, 8/32/64 bit, cmd+addr+dummy+data, CPOL/CPHA, duplex | 12-15, 5 | 100 MHz is ideal; 24 MHz ok up to the 4 MHz steps |
| 4 | Sigma-delta on GPIO4, targets -128..127, modulator 312 kHz / 1 MHz / 2 MHz | 4, 5 | 24 MHz |
| 5 | FRC1/FRC2 rates (/1, /16, /256): GPIO4 toggles every 1000 timer counts | 4, 5 | 1 MHz |
| 6 | iCache: 9 KB of straight-line GPIO4 toggles run from IRAM, then from flash cold, then warm | 4, 5 | 24 MHz |
| 9 | Slow sigma-delta: prescaler 255..0, several targets, 5 ms each (modulator clock measured at 52 MHz) | 4, 5 | 24 MHz |
| 13 | Sigma-delta matrix: prescalers 255..0 x targets 64/128/192, then 15 targets at prescaler 63; 3 ms per step; builds for 52/80/160 MHz CPU | 4, 5 | 24 MHz |
| 14 | Sigma-delta at every CPU/APB clock step (52, 80, 115, 160, 173, 231, 320 MHz): (255,64), (63,128), (15,192) per step; step j = j+1 pulses of 200 us on GPIO5 | 4, 5 | 24 MHz |
| 10 | iCache layout probe: data loads from flash 0x40280000+, GPIO4 pulse per load (wide = miss); stride walks + aliasing at S = 1 KB..256 KB. Probe flash CS (GPIO11) as an extra channel | 4, 5, CS | 24 MHz |
| 15 | iCache capacity (N = 128..2048 lines, two passes) and associativity (8 same-set candidates at S = 4K..64K, forward then backward); probe flash CS | 4, 5, CS | 24 MHz |
| 16 | Which SPI register sets the flash clock: prints the original SPI_CTRL / SPI_CLOCK as 32-bit words on GPIO4, then reads cache misses with SPI_CLOCK = sysclk, /2, /4, /8, /16, prescaler, and with SPI_CLOCK = 0 and SPI_CTRL fast/divider bits; flash CS width per miss | 4, 5, CS | 24 MHz |
| 17 | Interrupt-driven timers polled via the INTERRUPT register: CCOMPARE0 (40 cycles..1 ms), FRC1 auto-reload and one-shot, FRC2 alarm re-arm; GPIO4 high = armed, low = interrupt seen | 4, 5 | 24 MHz |
| 11 | I2S TX from the CPU FIFO: 16 words at 1 MHz, 2 MHz, 500 kHz BCK; GPIO15 BCK, GPIO2 WS, GPIO3 DATA; variant n announced by n pulses on GPIO4 | 15, 2, 3, 4, 5 | 24 MHz |
| 12 | Same as 11 but fed by SLC DMA (descriptor in DRAM); GPIO4 pulse after DMA done, 3 pulses on timeout | 15, 2, 3, 4, 5 | 24 MHz |

`hwtest0.bin` runs all six tests back to back in one image (no reflashing): before test k the firmware sends k short
20 us pulses on GPIO5, then the usual calibration pulse and test body. The cycle (about 0.3 s) repeats; capture pins 1, 2, 4, 5, 12-15
(8 channels) at 24 MHz in short windows, or only the pins of the test you want.

`hwtest7.bin` is the clock sweep: it runs the whole set at **52 MHz** (reset clock), then **80 MHz**, then **160 MHz** (CPU 160, APB 80; the
non-overclocked settings of cnlohr/nosdk8266, whose README lists 115/173/189/231/320/346 MHz as warranty-voiding or unreliable, so they are left out),
then does a software reset to get back to 52 MHz. Clock step j (1 = 52, 2 = 80, 3 = 160) is announced by j long (200 us) pulses on GPIO5, then the
usual k-short-pulse test markers. The 1 ms calibration pulse in every frame shows the real CPU clock at that step.

`hwtest8.bin` is the stress sweep: four rounds of the safe clocks (52, 80, 160 MHz), then one low-to-high ramp through every bootable setting from
the nosdk8266 table (52, 80, 115, 160, 173, 231, 320 MHz; 189 and 346 are left out: "frequently will not boot" / no register values), then a software
reset, and it starts over (the round counter lives in RTC user memory, so a power cycle restarts at round 0). Clock step i (1-based table index:
1 = 52, 2 = 80, 3 = 115, 4 = 160, 5 = 173, 6 = 231, 7 = 320) is announced by i pulses on GPIO5, 200 us wide in the safe rounds and 500 us wide in the ramp.
Every frame still has the 1 ms calibration pulse. Peripheral clock assumed per step is from the nosdk8266 README (115 -> APB 115, 173 -> 173, 231 -> 115,
320 -> 160, measured with hwtest14: the README said 80 but sigma-delta bit times show APB 160 at the 320 MHz setting), so a wrong UART/SPI timing at a step shows which assumption is off. If the board hangs at a step
(nosdk8266 says 173+ MHz may need a >0.2 s power-off to boot), power-cycle it; the last announced step is the one that failed.

Notes
- Test 3 runs the 10 and 20 MHz steps too; at 24 MHz capture they are too coarse to decode, treat them as a check that the clock exists.
- The emulator does not yet drive HSPI CLK/MOSI/CS pin waveforms (it decodes bytes only), so test 3 is mainly a reference for what real hardware does.
- MISO (GPIO12) is left floating in the duplex transfer, so the read-back value is meaningless.
- Test 6 needs the flash image to be exactly the one built here (code at flash offset 0x10000).

**HWTEST22**: [block erase and direct SPI0 command timing](FLASH_PATHS.md) — destructive 1 MiB probe of the ROM 64 KB block erase and direct sector/block erase and page program (WIP busy time); until it is run, the emulator times those paths with provisional estimates.

**Optional HWTEST18**: [full 1 MiB OTA flash timing probe](FLASH_LATENCY.md) —
separate one-shot, manually armed firmware built with `./build_flash_latency.sh`.
It deliberately erases and writes only 0x100000–0x1FFFFF on the confirmed
4 MiB Minespclone NoSDK layout. Default patterned mode compares FF/FE/AA/00
writes (1024 pages each); PATTERNS=0 retains the address-dependent baseline.
Capture GPIO4/GPIO5 for real ROM program/erase/read
latencies; see the guide for safety and capture details.

History, verified findings and open items: `docs/HARDWARE-VALIDATION.md`.

`decode16.py CAPTURE.sr` decodes a hwtest16 sigrok capture (D0 = GPIO5, D1 = GPIO4, D2 = flash CS, D6 = flash SCLK): the two register words and the
flash CS-low width per miss for each phase. `emu2sr.py emu.csv emu.sr [pin:ch,...]` turns an `esp8266emu --gpio-csv` run into the same
format (default `5:0,4:1,11:2,6:6`), so the emulator and the chip go through the same decoder.

`decode11.py CAPTURE.sr` decodes a hwtest11 sigrok capture (D0 = GPIO5, D1 = GPIO4, D2 = GPIO15 BCK, D3 = GPIO2 WS, D4 = GPIO3 DATA), verifying BCK/WS
rates, BCK-falling edge alignment, startup pipeline (64 zero rises cold, `L:0000 H:0000` before word 0), all 16 words, and underrun repeat. Use
`emu2sr.py emu.csv emu.sr 5:0,4:1,15:2,2:3,3:4` for emulator CSV output.

`decode12.py [--strict] CAPTURE.sr` decodes a hwtest12 sigrok capture (same wiring), checking DMA completion vs timeout pulses, BCK/WS rates, alignment,
words (`--strict` fails on any word mismatch), and underrun repeat.
