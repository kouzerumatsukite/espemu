# HWTEST22: block erase and direct SPI0 command timing

HWTEST18-21 measured whole ROM `SPIWrite`, `SPIRead` and `SPIEraseSector` calls. Two flash paths had no
measurement, so the emulator's timing for them is a **provisional estimate** until this probe is run:

- the ROM 64 KB `SPIEraseBlock` call (modelled as six times the sector erase time);
- direct SPI0 commands that skip the ROM (sector erase, block erase, 64-byte page program), where the chip holds
  the status register WIP bit while busy and ignores a second program or erase until it clears (page program uses
  the ROM page time, sector erase the sector model, block erase six sectors; a status write is 10 ms; chip erase
  16 s per 4 MiB, never measured).

The probe never writes the status register and never issues a chip erase.

## Destructive: read before flashing

Same scope and warnings as [HWTEST21](MECHANISM_PROBE.md): spare ESP8266 with the verified **4 MiB Minespclone
NoSDK** layout, backup first. The probe replaces the boot firmware at 0x0, and erases and reprograms only
**0x100000..0x1FFFFF (1 MiB)**, ending blank. LittleFS (0x200000) and EEPROM (0x3FB000) are outside. JEDEC
capacity `0x16` is required and cannot prove your layout. Do not use an erase-all upload. It waits for a fresh GPIO12
release, press, release before writing, never retries, and on a failed verify prints `FAIL` and holds GPIO4 and
GPIO5 high. Restore your normal firmware afterward.

## Build and run

```sh
cd examples/hwtest
./build_flash_paths_probe.sh
esptool.py --chip esp8266 --port YOUR_PORT write_flash 0x0 out-flash-paths/hwtest22-flash-paths-160mhz-40m.bin
python3 analyze_flash_paths_probe.py esplog.txt
```

Capture UART0 TX (GPIO1, 115200 8N1) raw before arming, then briefly ground GPIO12. The timed work takes under
a minute, then the 248 records print. Save through `PASS: records=248; all phases verified.` GPIO4 is high around
every timed operation, GPIO5 is high during each phase, so a logic-analyzer capture can rebuild the records if the
log is lost.

## Phases (each operation is verified)

| Phase | What | Question |
| --- | --- | --- |
| 0 | ROM `SPIEraseBlock`, 3 passes over 5 start states (blank, 00, FE, AA, only page 0) x 4 blocks | Block erase time vs content; relation to six sector erases |
| 1 | The same block, 12 program(00) / erase cycles | Fast/slow behaviour of a block |
| 2 | Direct sector erase (0x20), 3 passes x 32 sectors (16 blank, 16 fully 00) | WIP duration vs ROM sector erase; command-register latency |
| 3 | Direct block erase (0xD8), 2 passes x 8 blocks (4 blank, 4 fully 00) | WIP duration of a block erase |
| 4 | Direct page program (0x02), 64 bytes (FF, 00, 55, pseudo-random) x 16 | Chip page-program busy time vs ROM time |

`B,phase,pass,k,state,index,cmd_cycles,busy_cycles`: `cmd_cycles` is the time until the command register cleared,
`busy_cycles` the time until the call returned (ROM) or WIP cleared (direct). Times are CPU cycles.

## Limits

Whole-operation times at 160 MHz on one board at one temperature; direct times include the RDSR polling
interval (a few microseconds). Run the emulator check with `python3 test_flash_paths_probe.py` (about 3 minutes per
image; not part of `make check`; the validator runs in `tests/test_hwtest22.py`).
