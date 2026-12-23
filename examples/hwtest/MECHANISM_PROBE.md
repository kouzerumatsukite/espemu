# HWTEST21: erase timing mechanism probe

HWTEST20 found that 4 KiB erases take ~28 ms on blank or nearly blank sectors
but split into fast (~24 ms) and slow (~55 ms) groups once a sector holds
programmed data, in a deterministic pattern that follows erase order, not
sector address (sawtooth with periods 17 and 18 erases when ascending, 16 and
17 when descending, shifting one sector per pass). HWTEST21 tries to find what
drives it. It measures whole blocking ROM `SPIEraseSector` calls, not chip WIP.

> **Status:** the first physical run lost its UART log to a firmware bug (an
> uninitialized record counter; real RAM is not zeroed). The bug is fixed in
> `mechanism_probe.c`, but do not reflash: all 3,576 records were recovered
> from the capture with `sr_to_mechanism_log.py` and are in
> [HARDWARE-VALIDATION.md](../../docs/HARDWARE-VALIDATION.md). Use
> `--ram-fill 0xA5` when testing firmware in the emulator.

## Destructive: read before flashing

Same scope and warnings as [HWTEST20](ERASE_CONTROLS.md): spare ESP8266 with
the verified **4 MiB Minespclone NoSDK** layout, backup first. The probe
replaces the boot firmware at 0x0, erases and reprograms only
**0x100000..0x1FFFFF (1 MiB)**, **about 15-20 erase cycles per sector**
(sectors 5, 100 and 200 about 200), and ends blank. LittleFS (0x200000) and
EEPROM (0x3FB000) are outside. JEDEC capacity `0x16` is required and cannot
prove your layout. Do not use an erase-all upload. It waits for a fresh GPIO12
release, press, release before writing, never retries, and on a failed verify
prints `FAIL` and holds GPIO4 and GPIO5 high. Restore your normal firmware
afterward.

## Build and run

```sh
cd examples/hwtest
./build_mechanism_probe.sh
esptool.py --chip esp8266 --port YOUR_PORT write_flash 0x0 out-erase-mechanism/hwtest21-erase-mechanism-160mhz-40m.bin
python3 analyze_mechanism_probe.py esplog.txt
```

Capture UART0 TX (GPIO1, 115200 8N1) raw before arming, then briefly ground
GPIO12. The timed work takes about **4 minutes**, then the 3,576 records print
(about 20 s). Save through `PASS: erases=3576; all phases verified.` A logic
analyzer is optional: GPIO4 is high around every timed erase, GPIO5 is high
during each phase; at 1-2 MS/s the whole run needs a lot of capture memory.

## Phases (each erase is followed by a blank check of its sector)

| Phase | What | Question |
| --- | --- | --- |
| A | Sectors 5, 100, 200: 72 times program 16 pages with 00, then erase the same sector | Is the slow/fast pattern a property of the sector, of its erase count, or of a global counter? Does it alternate? |
| B | Sectors 5+6 and 5+200 alternate, each fully programmed before every erase, 72 cycles | Does a sector follow its own count or the shared count, and does adjacency matter? |
| C | Three passes over all sectors with only d = 1, 2, 3, 4, 6, 8, 12 or 16 pages programmed (first pages, last pages, another assignment), ascending erase | At what density does bimodality start, and does it matter which pages are programmed? |
| D | All-00 start, nine erase orders: ascending, pairs swapped, evens then odds, strides 3, 5, 17, 19, 37 and column-major | What determines the sawtooth: distance between consecutive erases, address, or count? |

`E,phase,pass,k,sector,pages,cycles,start_cycles_div1024` gives erase time
(cycles) and elapsed time per erase. The analyzer prints slow/fast strings
(S for 40 ms or more) per series, mean erase time per programmed-page count and
run lengths per order.

## Limits

Whole ROM calls at 160 MHz on one board at one temperature. Phases run back
to back, so wear and heating accumulate. The probe cannot see the chip's
internal erase steps; it can only narrow down what the timing depends on.

## Recovering a run from the capture

If the UART log is lost but a 6 MS/s capture with GPIO4 on D6 spans the run:

```sh
python3 sr_to_mechanism_log.py capture.sr recovered.txt
python3 analyze_mechanism_probe.py recovered.txt
```

The tool ignores pulses under 5 ms (boot noise) and over 200 ms (the arming
pulse), requires exactly 3,576 erase pulses, and rebuilds each record from the
fixed plan, so cycles carry one sample (0.17 us) of quantization.
