# HWTEST20: erase timing by start state, order and idle time

HWTEST18 found a bimodal 4 KiB sector erase time (about 28 ms and 59 ms) and a
second capture shifted the pattern by about seven sectors and moved the slow
group to 50-53 ms. The cause is unknown; the pre-erase data was not controlled.
This probe measures whole blocking ROM `SPIEraseSector` calls (not chip WIP)
after known start states so the next report can rule hypotheses in or out. It
also times every 256-byte program across the whole 1 MiB range for 00, FE and
AA, which checks whether HWTEST19's slow 00 tail leans toward later sectors.

## Destructive: read before flashing

Use only a spare ESP8266 with the verified **4 MiB Minespclone NoSDK** layout and
a backup of anything you need. Flashing at `0x0` replaces the boot firmware.
After arming it erases **all 256 sectors of 0x100000..0x1FFFFF (1 MiB) ten
times** and programs most of that range five times with 00 plus FE, AA and a
sparse pattern, so each sector uses about 10 erase cycles. It ends blank. It
never touches below 0x100000 or at/above 0x200000 (LittleFS at 0x200000 and
EEPROM at 0x3FB000 are outside). It needs JEDEC capacity byte `0x16`, which
cannot prove your partition layout. Do not use an erase-all upload. Restore
your normal firmware afterward. On every boot it waits for a fresh GPIO12
release, press-to-ground, release before writing. A failed verification
prints `FAIL`, holds GPIO4 and GPIO5 high and never retries.

## Build and run

```sh
# Needs xtensa-lx106-elf-gcc and esptool (v5 and 4.8 work).
cd examples/hwtest
./build_erase_controls.sh
esptool.py --chip esp8266 --port YOUR_PORT write_flash 0x0 out-erase-controls/hwtest20-erase-controls-160mhz-40m.bin
```

Prebuilt images are in the project files under `hwtest/hwtest20/`. Capture
UART0 TX (GPIO1, 115200 8N1) **raw, without added timestamps**, start the
monitor before arming, then briefly connect GPIO12 to GND and release. The
run takes about **3 minutes**, then prints about 15,000 lines (roughly 30 s at
115200 baud). Save everything through the final line `PASS: 2560 erases, 12288
timed writes; all passes verified.` A reset or power loss makes the log
incomplete. A logic analyzer is optional (the UART records are complete): GPIO4
is high around each timed erase and program call, GPIO5 is high for each pass
(and a 1 ms reference pulse before the test). The whole run is about 150 s, so
use at most 1-2 MS/s and mind capture memory.

```sh
python3 examples/hwtest/analyze_erase_controls.py esplog.txt
```

## What each pass does

All passes erase the same 256 sectors (4 KiB each, 0x100000 + n*0x1000). Every
program and erase pass is followed by a full-range readback verify.

| Step | Start state | Erase order | Question |
| ---: | --- | --- | --- |
| 0 | Unknown (leftovers) | ascending | Same as HWTEST18's situation |
| 1 | Blank (just erased) | ascending | Does erasing a blank sector differ? |
| 2 | All 00 | ascending | Fully programmed start; also times 4096 00 programs |
| 3 | All 00 | ascending | Reproducibility of step 2, sector by sector |
| 4 | All 00 | descending | Does order matter? |
| 5 | All 00 | strided (n*37 mod 256) | Is it neighbour/block dependent or per sector? |
| 6 | All 00 | ascending, 200 ms idle before each | Does back-to-back operation matter? |
| 7 | All FE | ascending | One zero bit per byte; also times 4096 FE programs |
| 8 | All AA | ascending | Four zero bits per byte; also times 4096 AA programs |
| 9 | Only page 0 of each sector is 00 | ascending | Does a little programmed data matter? |

Erase records `E,step,sector,order_index,cycles,start_cycles_div1024` give
time per sector and the elapsed time (for drift/temperature). Program records
`W,slot,step,page_index,cycles_div4` cover all 4,096 pages for 00 (step 2),
FE (step 7) and AA (step 8). The analyzer prints per-step erase distributions,
per-sector correlation between steps (with the best sector shift), erase time by
sector index inside each 64 KiB block, and program tails by quarter of the range.

## Limits

These are whole ROM-call times at one CPU speed (160 MHz), one board and one
temperature. The first step's start data is unknown and steps run
back to back, so wear and heating accumulate over the run; the repeat in
step 3 and the idle in step 6 are the controls for that. It does not
isolate flash busy time; use CS#/CLK probing for that.
