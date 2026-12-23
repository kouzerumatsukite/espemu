# HWTEST18: 1 MiB OTA flash timing target (bare metal, ESP8266)

For a follow-up that balances pattern assignments across the same pages and
sectors, see [HWTEST19 program controls](PROGRAM_CONTROLS.md).

Created by CutieDot for Kouzy, 2026-12-22 21:20 WITA (UTC+08:00).
This measures **actual blocking Boot ROM SPI calls on the board**, not
emulator wall time. The generated image contains only IRAM code and DRAM
data; SPI cache is disabled throughout the experiment.

## ⚠ Destructive test — reserved OTA region only

**Use a spare/test ESP8266 with the confirmed 4 MiB Minespclone NoSDK layout.
Back up your firmware and saves first.** The probe itself overwrites the
entire **0x100000–0x1FFFFF (1 MiB)** OTA range when armed, even if that
range held an older OTA image. It never erases below 0x100000, at/above
0x200000, or performs a chip erase. The NoSDK LittleFS starts at 0x200000
and EEPROM is at 0x3FB000; these are outside the test range. Loading the
probe at 0x0 replaces the existing boot firmware, so reflash your normal
firmware afterward. **Do not use an erase-all operation when uploading.**
The capacity check is based on the JEDEC density byte (0x16 = 4 MiB);
it cannot establish an arbitrary firmware's partition layout.

Each boot waits for a **fresh GPIO12 low then high** transition with
internal pull-up. Press/ground GPIO12 after the prompt and release it.
This deliberately arms exactly one test; it does not repeat forever.
No GPIO12 trigger means no writes. If a test fails, it stops rather than
retrying. A reset requires a fresh arm.

## Build and flash

```sh
# Requires xtensa-lx106-elf-gcc, binutils and esptool (tested 4.8.1).
cd examples/hwtest
./build_flash_latency.sh
# Default: patterned probe. (Optional) MHZ=80 ./build_flash_latency.sh
# 160 MHz CPU (80 MHz APB); choose the desired flash header DIO freq:
esptool.py --chip esp8266 --port YOUR_PORT write_flash 0x0 out-flash-latency/hwtest18-patterns-160mhz-40m.bin
# Then repeat with hwtest18-patterns-160mhz-80m.bin if desired.
# Optional original address-dependent baseline: PATTERNS=0 ./build_flash_latency.sh
```

Both 40m and 80m are *header requests*. Actual SPI0 command clock should
be measured on the bus if available. Do not use the 80m variant on a board
that is unstable at that flash clock.

## Logic analyzer hookup and timing

| Signal | ESP8266 pin | LA channel suggestion |
| --- | --- | --- |
| Phase/reference | GPIO5 | D0 |
| Timed ROM call pulse | GPIO4 | D1 |
| Arm | GPIO12 (briefly to GND) | optional |
| UART0 TX (115200 8N1) | GPIO1 | optional D2 or USB serial |
| Flash chip select (optional) | GPIO11 / external flash CS# | optional |
| Flash clock (optional) | GPIO6 / flash CLK | optional |
| Flash IO (optional) | GPIO7 IO1, GPIO8 IO0, GPIO9 IO2, GPIO10 IO3 | optional |
| Ground | GND | LA ground |

The marker pins alone are sufficient. Use a high-impedance 3.3 V logic
analyzer and avoid loading/touching the flash bus if it is inaccessible.
Use a streaming capture if the analyzer has limited memory: full sector
erase time varies widely by flash part and may require a long capture.
Approx. 1–4 MS/s is already useful for GPIO call pulse widths; for full
SPI decoding use a sample rate several times the actual bus clock rather
than relying on a 24 MHz analyzer at a 40/80 MHz clock.

Open the serial monitor at 115200 8N1 if available. Start LA recording
**before** arming. The 500 ms lead-in gives time after the arm release.

| Sequence | GPIO5 | GPIO4 | Count |
| --- | --- | --- | ---: |
| Reference | 1 ms high then 10 ms low | low | 1 calibration |
| Erase phase | high | high across each SPIEraseSector call | 256 × 4 KiB |
| Gap | low | low | >=100 ms plus UART summary |
| Program phase | low | high across each SPIWrite call | 4096 × 256 B |
| Gap | low | low | >=100 ms plus UART summary |
| Read & verify | high | high across each SPIRead call | 4096 × 256 B |
| Pass | two 5 ms GPIO5 pulses | low | end |
| Failure | both high indefinitely | high | error details over UART |

A 20 us low gap separates every operation. Each GPIO4 pulse measures
ROM API latency including command, status polling and a small
GPIO/CCOUNT overhead; data generation, verification and UART reporting
happen outside this pulse. The UART reports counts, min/mean/max in CPU
cycles, JEDEC ID and PASS/FAIL. Divide cycles by the configured CPU MHz
to get microseconds. 1 ms GPIO5 reference independently checks CPU clock.
Remember the 32-bit CCOUNT wraps; the probe uses per-call unsigned deltas
and 64-bit sums, not endpoint subtraction over the whole 1 MiB phase.

### Bit-density timing test (default)

Kouzy asked whether programming zeros versus ones takes a different time.
Every page uses the same aligned 256-byte ROM SPIWrite request (including
all-FF pages). Each sector gets four pages of each pattern:

| Pattern | Bits intended to change per byte on freshly erased NOR | Pages per 1 MiB |
| --- | ---: | ---: |
| FF | 0 | 1024 |
| FE | 1 | 1024 |
| AA | 4 | 1024 |
| 00 | 8 | 1024 |

The sequence rotates by one pattern in each successive 4 KiB sector:
sector 0 FF/FE/AA/00 (repeat four times), sector 1 FE/AA/00/FF, sector 2
AA/00/FF/FE, sector 3 00/FF/FE/AA, then repeat. Hence each cell of the
16-page sector receives every pattern equally over the 256 sectors;
the benchmark does not confound a fixed pattern with a fixed page offset.

For decoding individual GPIO4 pulses during the **program phase**,
with zero-based program pulse ordinal p, group index =
`(p + p // 16) % 4` (FF, FE, AA, 00). UART emits an aggregate PROGRAM
row and four PROGRAM_FF/FE/AA/00 rows with count/min/mean/max cycles.
A ROM implementation could skip an all-FF page; the logic analyzer
flash CS/CLK/IO trace and busy-status polls can tell whether a physical
page program actually occurred. Compare call latency and flash busy time
separately. NOR charges and programs many cells in parallel: more zero
bits do not imply a linear timing multiplier. See [Infineon's explanation
of pattern-dependent page-program timing](https://community.infineon.com/t5/Nor-Flash/Writing-to-S25FL256S-slower-than-S25FL256L/td-p/107939).

Every word is verified against its assigned page pattern over the full
range. Unlike the optional address-dependent baseline, equally patterned
pages cannot detect every possible same-pattern address alias. The
programmed data is left in OTA after success. A second
manually armed run measures erase time on a previously programmed area,
which is more realistic than erasing a blank area.

Send the capture (Sigrok .sr, VCD or CSV) and UART output if you can,
together with board/flash model if known, flash variant and whether the
range was previously blank or programmed. We will use the trace to
estimate an opt-in ESPemu timing profile, not claim any particular
vendor's timing without the real hardware result.

## First physical results

The [2026-12-23 NodeMCU hardware report](../../docs/HWTEST18_FLASH_TIMING.md)
contains exact UART counts, decoded LA pulse timings, the two erase-latency
populations, and preliminary emulator calibration guidance.

## Emulator safety/functional tests

```sh
# From repository root after make and building the firmware:
python3 examples/hwtest/test_flash_latency.py
# Optional original address-dependent baseline:
# PATTERNS=0 examples/hwtest/build_flash_latency.sh
# python3 examples/hwtest/test_flash_latency.py --baseline
```

The test constructs disposable 4 MiB images with canary bytes in **all**
non-OTA ranges, runs both binaries through ESPemu with GPIO12 scripting,
and checks exact written data, all 3 MiB outside the range unchanged,
and the 256/4096/4096 pulse counts. In patterned mode the four UART groups
must each report 1024 pages, and each pattern must have 64 occurrences
at every physical page offset within the sector. Extra runs verify no arm = no write and
wrong JEDEC size = no write. The test verifies the default measured
ROM-call timings (program and read exactly; erase within the model's range);
use `--flash-latency off` to test the instant path. These emulator
timings are not independent measurements of real hardware.

Reference: the [Minespclone NoSDK partition layout](https://github.com/kouzerumatsukite/Minespclone/blob/main/platforms/nosdk8266/README.md)
and [Espressif ROM symbol addresses](https://github.com/espressif/ESP8266_NONOS_SDK/blob/master/ld/eagle.rom.addr.v6.ld).
