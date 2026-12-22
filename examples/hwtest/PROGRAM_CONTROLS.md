# HWTEST19: controlled page-program timing

This experiment investigates the page/sector pattern seen in the two HWTEST18
captures. It measures whole blocking ROM `SPIWrite` calls on the board, not
isolated chip busy time. HWTEST18's `(page + sector) % 4` assignment couples
page parity to sector parity for a fixed pattern; this probe varies that
assignment for the **same physical pages** across multiple rounds.

## Destructive: read before flashing

Use only a spare ESP8266 with the verified **4 MiB Minespclone NoSDK** partition
layout and a backup of anything you need. Flashing the probe at `0x0` replaces
the boot firmware. After arming, it erases and rewrites **16 separate 4 KiB
sectors (64 KiB total)**, with start addresses `0x100000 + n*0x11000` for
`n = 0..15` (last sector `0x1FF000..0x1FFFFF`), eight times per sector, and
leaves the final test data there. This consumes eight erase cycles per sector
per run. LittleFS
at `0x200000` and EEPROM at `0x3FB000` are outside the test region. A 4 MiB
JEDEC ID cannot verify your partition layout; do not use another device unless
you have independently confirmed that range is expendable. Do not use an
`erase_flash`/erase-all command. Restore your normal firmware afterward.

The chip must report JEDEC capacity byte `0x16`. On every boot the probe waits
for a fresh GPIO12 release → press-to-ground → release before writing anything.
There is no automatic retry. A verification failure stops the test, prints
`FAIL`, and holds GPIO4 and GPIO5 high. A reset requires another fresh arm.

## Build and run

```sh
# Requires xtensa-lx106-elf-gcc and esptool (4.8.1 works).
cd examples/hwtest
./build_program_controls.sh
# Pick the 160 MHz CPU, 40 MHz DIO header image first:
esptool.py --chip esp8266 --port YOUR_PORT write_flash 0x0 out-program-controls/hwtest19-program-controls-160mhz-40m.bin
```

Connect UART0 TX (GPIO1) to a 115200 8N1 serial monitor, and capture the
**complete raw UART log** without added line timestamps. Start the monitor and,
if using a logic analyzer, its capture before arming. After the prompt, briefly
connect GPIO12 to GND and release it. The test waits 500 ms before starting.
Save the full log through the final `PASS`; printing the 2,048 records happens
only **after** the timed operations and takes several seconds at 115200 baud.
No log is complete if power/reset interrupts it. Build `MHZ=80` for a separate
80 MHz CPU run. The 40m/80m suffix is a flash-header request; the actual flash
bus clock is not measured by this probe.

An LA is optional: the UART results alone contain per-call CCOUNT deltas.
GPIO4 is high around each timed write; GPIO5 is high for each program burst,
with a 1 ms reference pulse before the experiment. Record at least 1–4 MS/s;
6 MS/s matches the prior captures. Connect the LA ground and use 3.3 V-safe,
high-impedance inputs. Each of eight bursts has 256 GPIO4 pulses; adjacent
pulses have at least a 20 µs low gap, and bursts have at least 100 ms low
between them (plus erase/verification time). Erase and read calls are not
marked on GPIO4. The eight rounds take seconds on real flash, so allow
sufficient capture memory. Optional CS#/CLK/IO probing at a sufficiently high
sample rate can distinguish command/poll activity; GPIO pulses alone cannot.

## Experimental design and interpretation

The 16 sampled sectors are evenly spread across the 1 MiB OTA range, including
both physical sector parities and the early and late areas of HWTEST18.
Each round erases all 16 sectors, confirms every page reads all-FF, programs
each 256-byte page once, then verifies every programmed word. Each round is
checked before the next erase. In rounds 0–3 the 256 pages run in ascending
address order; in rounds 4–7 they run in descending order. Each address has
patterns FF, FE, AA, 00 exactly once in each direction, with the same assigned
pattern in rounds `r` and `r+4`:

```
pattern_index = (page_in_sector + sector_index + round) % 4
index 0 = FF, 1 = FE, 2 = AA, 3 = 00
```

Thus each pattern appears at each page offset in both even and odd sectors,
with 64 observations per sector-parity/page-parity cell per direction. Each
address/pattern has a forward/reverse pair, allowing matched comparisons.
This balances pattern against page and sector position across rounds; it does
**not** eliminate every confound. All forward rounds precede all reverse
rounds, so order also changes with elapsed time, temperature, prior erases and
round number. Each address is tested eight times, not indefinitely; statistics
from one board do not establish a chip-wide mechanism. Blank verification is a
logical readback, not proof of identical physical cell state.

The UART table is sorted by physical address within each round even for reverse
rounds. `P,round,sector,page,pattern_index,cycles` uses zero-based indices;
absolute flash address is `0x100000 + sector*0x11000 + page*256`. For LA pulse
ordinal `k` within a burst, the page index is `k` for rounds 0–3 and `255-k`
for rounds 4–7. Divide cycles by the printed `CPU_MHz`; GPIO and CCOUNT
instrumentation add a small amount around the ROM call. All 2,048 CCOUNT
measurements occupy 8 KiB of DRAM and are emitted after the measurements.

Analyze an unmodified complete UART log:

```sh
python3 examples/hwtest/analyze_program_controls.py YOUR_LOG.txt
```

The parser rejects missing, malformed, duplicate, out-of-range, or inconsistent
records and requires final PASS. It prints pattern/direction means, paired
reverse-minus-forward means at the same address/pattern, and parity groups.
Send the original UART log and, if available, the `.sr` capture, board/flash
model, and observations about temperature or power resets. Do not interpret
any pair of means as proving a physical mechanism without further controls.

## Emulator-only checks

```sh
make -j4 build/esp8266emu
python3 examples/hwtest/test_program_controls.py
python3 -I tests/test_hwtest19.py
```

The emulator test builds disposable 4 MiB images for both flash-header
variants, checks all 2,048 records and pulses, final contents and the complete
outside-range canaries, plus no-arm and wrong-ID cases. It does not measure
physical flash latency or perform a hardware run.
