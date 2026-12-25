# Hardware validation: real ESP8266 vs the emulator

Handoff document. It records how the emulator was checked against a real chip with bare-metal test images and a logic analyzer, what was
verified, what was changed in the emulator because of it, and what is still open. Start with "Open items" if you are picking this up.

Image sources: `examples/hwtest/` (`hwtest.c`, `build.sh`, `README.md` with the per-image pin table). Emulator code referenced below is under `src/`.

## 1. Setup and workflow

- **Board**: NodeMCU LoLin (not a D1 mini). D1 = GPIO5, D2 = GPIO4, D4 = GPIO2, D5..D8 = GPIO14/12/13/15, RX = GPIO3, TX = GPIO1. The flash pins are on the
  left header: `SC` = flash CS (GPIO11), `SK` = SCLK, `S0` = MISO, `S1` = MOSI. D3 = GPIO0.
- **Analyzer**: a Saleae-class device (USB 2.0, practical maximum 24 MS/s, times out above that), used with Saleae software (CSV export) and sigrok/PulseView
  (`.sr` and VCD). Typical channels: D0 = GPIO5 (sync), D1 = GPIO4 (signal), D2 = flash CS, D4..D6 = flash MISO/MOSI/SCLK probes.
- **Loop**: build images, the user flashes one at 0x0 (`esptool write_flash 0x0 hwtestN.bin`, the web flasher keeps the header: DIO, 4 MB, 40m), captures,
  the capture is decoded and compared with a headless emulator run of the same image, and the emulator is fixed where it differs.
- **Capture formats**: Saleae CSV (`Time, Channel 0..n`); sigrok VCD (`$timescale 100 ps`); sigrok `.sr` = a zip with `metadata` and `logic-1-N` raw chunks,
  one byte per sample, bit n = channel Dn, `samplerate` in the metadata. The Saleae `.sal` format cannot be parsed. Decode `.sr` by concatenating the chunks.
- **Every image** repeats a frame: a 1 ms calibration pulse on GPIO5 (80000 CPU cycles, so its width shows the real CPU clock), a gap, then GPIO5 stays high
  while the test body runs. Test signals are on GPIO4 unless noted.
- **Emulator side** (headless): `build/esp8266emu --flash IMG --flash-size 4194304 --speed 0 --max-seconds S --quiet --gpio-pins 4-5,11 --gpio-rate 160M --gpio-csv out.csv`
  (add `--icache-spi` to get flash CS/SCLK waveforms on pins 6..11). Closing stdin makes the emulator quit after ~1 ms, so feed it `(sleep N) |`.
- **Built binaries** are not in the repo. They live in the project files folder `/mnt/project-files/hwtest/` (top level = 80 MHz builds with long names,
  plus `52mhz/`, `80mhz/`, `160mhz/` with all images). Rebuild with `MHZ=52|80|160 OUT=dir examples/hwtest/build.sh` (needs `gcc-xtensa-lx106`,
  `binutils-xtensa-lx106`, `esptool`). Emulator-run CSV references from the first tests are `emu-test*.csv` in that folder.

## 2. Images and status

| N | What it tests | Real capture | Result |
|---|---------------|--------------|--------|
| 1 | GPIO timing (square waves, back-to-back writes, counter) | yes | Matches within a few cycles; not tuned (section 4) |
| 2 | UART0/UART1 formats, break, inverted TX | yes | All formats decode 100%; bit times exact |
| 3 | HSPI (clock, 8/32/64 bit, CPOL/CPHA, duplex) | yes (no CS/MISO) | Bytes and clock exact; busy time and duplex clocks differ (section 4) |
| 4, 9, 13 | Sigma-delta (targets, prescalers, matrix) | yes | Exact |
| 5 | FRC1/FRC2 counting rates (/1, /16, /256) | yes (8 MS/s) | Matches within 0.5..1 us per step |
| 6 | iCache on instruction fetch (IRAM vs flash cold/warm) | yes (80 MHz, 8 MS/s) | Warm flash = IRAM (76.75 us); cold miss penalty 456.6 us real vs 486.4 us emu (store timing differs per item 4) |
| 7, 8 | Clock sweep / stress sweep (52, 80, 115, 160, 173, 231, 320 MHz) | via 14 | See clock tree |
| 10, 15 | iCache layout probes with flash CS as extra channel | yes | Layout and replacement verified, flash clock found |
| 11 | I2S TX from the CPU FIFO (GPIO15 BCK, GPIO2 WS, GPIO3 DATA) | yes (80 MHz, 8 MS/s) | Done, I2S TX pins + pipeline/underrun modelled; decode with `decode11.py` |
| 12 | I2S TX via SLC DMA (GPIO15 BCK, GPIO2 WS, GPIO3 DATA) | yes (80 MHz, 8 MS/s) | Verified (`SLC_RX_DONE` immediate, no timeouts); decode with `decode12.py`; `w[4..5]` anomaly open (section 5) |
| 14 | Sigma-delta at every clock step | yes | Exact; gave the APB per clock step |
| 16 | Does SPI0_CLOCK (0x60000218) set the flash clock, or only SPI_CTRL? Prints the original SPI_CTRL/SPI_CLOCK words on GPIO4 | yes (80 MHz, 24 MS/s) | Done, emulator fixed; decode with `decode16.py` |
| 17 | Timer interrupts polled via INTERRUPT: CCOMPARE0, FRC1 reload/one-shot, FRC2 alarm; phases 4..7 probe DPORT EDGE_INT_ENABLE bits | yes (v1..v4) | Done, emulator fixed |
| 18 | 1 MiB OTA flash erase, four program bit-density patterns, 256 B readback | yes (160 MHz, 6 MS/s) | PASS: all 8,448 operation pulses and UART agree; [physical timing report](HWTEST18_FLASH_TIMING.md). Program/erase/read ROM-call timing is modelled (`--flash-latency`, default `hwtest18-28`). |
| 19 | Balanced page-program probe: 16 sectors x 8 rounds, FF/FE/AA/00 at every page position, ascending then descending ([PROGRAM_CONTROLS.md](../examples/hwtest/PROGRAM_CONTROLS.md)) | yes (160 MHz CPU, 40m header, 6 MS/s LA, UART log) | PASS, 2,048 records. Program time depends on the data pattern only: FF 328.0 us, FE 594.4 us, AA 595.9 us, 00 599.5 us. No page-parity, sector-parity or direction effect (<=1.3 us mean, one 00 cell ~1.8 us). HWTEST18's parity pattern was an artifact of its pattern rotation. Emulator constants (328.11/594.49/595.69/598.10 us) already agree within 1.5 us, so no model change. |
| 20 | Erase timing by start state (unknown, blank, 00, FE, AA, sparse), erase order and idle time over 256 sectors; per-page program timing over the whole 1 MiB ([ERASE_CONTROLS.md](../examples/hwtest/ERASE_CONTROLS.md)) | yes (160 MHz CPU, 40m header, UART log + 6 MS/s LA) | PASS, 2,560 erase and 12,288 write records. Erase is fast (27.8 ms) for blank and for nearly blank sectors, but bimodal (~24 / ~55 ms) once a sector holds programmed data, in a deterministic, repeatable pattern that depends on erase order. See the HWTEST20 section below. Emulator still uses a fixed 28 ms. |
| 21 | Erase mechanism probe: same-sector repeats, two-sector ping-pong, programmed-page density sweep, nine erase orders ([MECHANISM_PROBE.md](../examples/hwtest/MECHANISM_PROBE.md)) | yes (160 MHz CPU, 40m header, 6 MS/s LA) | UART log lost to a firmware bug (uninitialized record counter); all 3,576 erases recovered from the capture's GPIO4 pulses. Slow erases depend on how much programmed data is still in the range, not on the sector or its own erase count. See the HWTEST21 section below. Firmware fixed; not reflashed. |

### HWTEST19 logic-analyzer capture (6 MS/s, D6 = GPIO4)

The `.sr` capture has exactly 2,048 GPIO4 pulses, one per program call. Matched pulse by pulse to the UART records, the analyzer reads 0.14 us longer on average (sd 0.07 us, max 0.29 us), within one 0.17 us sample. Each round starts after a ~937 ms gap (erase plus verify of the previous round). Per-pattern distribution over 512 writes each (forward and reverse):

| Pattern | Mean | p50 | p95 | p99 | Max | sd |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| FF | 328.11 us | 328.17 | 328.33 | 328.33 | 328.33 | 0.10 |
| FE | 594.53 us | 594.33 | 595.9 | 597.3 | 598.8 | 0.7 |
| AA | 595.78 us | 594.5 | 600.3 | 603.2 | 605.2 | 2.1 |
| 00 | 600.31 us | 598.9 | 609.5 | 615.3 | 618.5 | 5.0 |

- FF is deterministic. The spread grows with the number of zero bits, as upward excursions from a near-constant median. The emulator models the mean only, with no jitter.
- No page-parity, sector-parity, direction or round effect. The one high 00 cell (sector parity 1, page parity 0, ~1.6 us) is the tail.
- 83 of 512 00 writes exceeded 605 us; 66 of them were in sectors 7-15 and 17 in sectors 0-6. No link to the previous write's pattern or the page offset was found. Suggestive only; cause unknown.

### HWTEST20 results (160 MHz, 40m header, 4 MiB flash)

Per-pass erase times for 256 sectors (UART records; the logic analyzer agrees to 0.003 ms on all 2,173 erase pulses it captured, but it stopped partway through pass 8):

| Step | Start state, order | Mean | p05 / p50 / p95 (ms) | Fast (<40 ms) / slow |
| ---: | --- | ---: | --- | --- |
| 0 | unknown leftovers, ascending | 38.07 | 26.5 / 29.4 / 50.9 | 137 / 119 |
| 1 | blank, ascending | 27.82 | 26.9 / 27.7 / 30.0 | 256 / 0 |
| 2 | all 00, ascending | 38.38 | 23.2 / 26.1 / 56.9 | 136 / 120 |
| 3 | all 00, ascending (repeat) | 38.26 | 23.1 / 26.1 / 55.2 | 136 / 120 |
| 4 | all 00, descending | 39.93 | 22.8 / 40.1 / 55.2 | 128 / 128 |
| 5 | all 00, strided (n*37) | 38.75 | 23.2 / 39.0 / 54.9 | 135 / 121 |
| 6 | all 00, ascending, 200 ms idle before each | 38.05 | 22.9 / 26.0 / 54.9 | 137 / 119 |
| 7 | all FE, ascending | 42.35 | 27.1 / 30.1 / 61.2 | 134 / 122 |
| 8 | all AA, ascending | 42.20 | 27.0 / 29.9 / 60.9 | 134 / 122 |
| 9 | page 0 of each sector 00, rest FF, ascending | 27.99 | 26.6 / 28.0 / 31.1 | 256 / 0 |

- **The bimodality needs programmed data.** Blank sectors and sectors with only one programmed page erase in about 28 ms with a narrow spread. Fully programmed sectors split into a fast mode (about 24 ms for 00, about 27-30 ms for FE/AA) and a slow mode (about 55 ms for 00, about 61 ms for FE/AA). The data pattern shifts the modes but does not choose between them.
- **It is deterministic, not random.** Step 3 repeats step 2's structure (r = 0.99 after a one-sector shift) and 200 ms of idle changes nothing (step 6).
- **It follows the erase sequence, not the sector address.** Plotted by erase order, ascending passes show a sawtooth: slow runs of 15, 14, 13, ... erases alternating with fast runs of 3, 4, 5, ..., ending in a long fast tail. Slow starts every 18 erases and fast starts every 17 (a beat between two periods). Descending order gives periods 17 and 16. Strided order is different again (the first ~100 erases slow, the last ~100 fast). The pattern shifts by one sector per erase pass (+1, +4, +5, +6 for steps 3, 6, 7, 8 against step 2), which matches the seven-sector shift seen between the two HWTEST18 captures.
- The cause is not identified. It is not elapsed time (idle changes nothing) and not pure address.
- **Program tail rises through the range.** Mean 256-byte program time by quarter of the range, ascending pass: 00 596.5, 598.2, 600.0, 603.2 us; AA 594.9, 595.2, 595.6, 596.6 us; FE flat at 594.3-594.4 us. 00 reaches p99 619.9 us and max 636.5 us. Address and elapsed position in the pass are confounded here.
- **Emulator impact.** Sector erase time is now modelled from the programmed pages left in the flash (see the user manual). Checked by running HWTEST20 and HWTEST21 in the emulator on blank flash against the hardware: HWTEST20 step means agree within 1.5 ms (all-00, FE, AA and sparse start states; 92.3 s emulated against 95.2 s measured total erase time), HWTEST21 all-00 erase orders 38.4 ms against 37.9-38.5 ms, partial-density passes 32.2 ms against 31.6-31.8 ms, and single-sector repeats 23.1 ms against 21.7-24.0 ms. Not reproduced: the ascending-order sawtooth, and the fast/slow split is a little later in a wipe than on hardware.

### HWTEST21 results (160 MHz, 40m header; recovered from the logic-analyzer capture)

The shipped image kept its record counter in `.bss` without initializing it. The emulator zero-fills RAM, so the test passed there, but real RAM is not zeroed: the board wrote records at a garbage address and then printed garbage and crashed, and no UART records survived. The GPIO4 marker pulse of every timed erase was in the 6 MS/s capture (3,576 pulses, plan order known), so `sr_to_mechanism_log.py` rebuilt all records from it (widths to within one 0.17 us sample, plus start times). The firmware is fixed (`nrec` initialized, count self-check), `--ram-fill BYTE` was added to the emulator (the old image halts under `--ram-fill 0xA5`), and the tests use it.

- **A, one sector erased 72 times (sectors 5, 100, 200):** always fast, 20.0-25.2 ms (sd 0.4-1.4 ms), no slow erase in 216 cycles.
- **B, two sectors alternating (5+6 and 5+200), 72 cycles each:** always fast (means 22.3-25.6 ms), no slow erase, adjacent or distant. Sector 6 runs about 3 ms slower than sector 5.
  So the slow mode is not a property of a sector, of its own erase count, or of a neighbouring programmed sector.
- **D, all 256 sectors programmed with 00, nine erase orders:** the share of slow (>=40 ms) erases falls with how many sectors of the pass are already erased, whatever the order:

| Order | slow in erases 0-63 | 64-127 | 128-191 | 192-255 |
| --- | ---: | ---: | ---: | ---: |
| ascending | 86% | 53% | 39% | 9% |
| pairs swapped | 86% | 53% | 39% | 9% |
| evens then odds | 78% | 31% | 11% | 5% |
| stride 3 / 5 / 17 / 19 / 37 | 100% | 73-91% | 2-14% | 0% |
| column-major | 100% | 77% | 0% | 0% |

  Slow erases average about 47-54 ms and fast about 24-31 ms. Ascending order, and pairs swapped, add a regular fine structure on top (slow runs of 17, 15, 14, 13, ... alternating with fast runs of 2, 3, 4, 6, ...), which strided orders do not show.
- **C, partial programming (1-16 pages per sector, ascending):** mostly fast (28.8-33 ms mean; 0-5 of 32 slow per density). Fast-mode time falls from about 33 ms at 1 page to about 29 ms at 16 pages. The same ascending run structure is visible.
- **Reading:** erase time depends on a chip-wide quantity, such as how much programmed data remains in the range, and not on the sector. A few programmed sectors erase fast (about 22 ms, faster than a blank 28 ms erase), and a mostly programmed range erases slowly at first. The cause is not identified. This ties HWTEST18's and HWTEST20's pass-to-pass shifts to the changing amount of programmed data. The emulator's erase model uses the programmed page count of the flash (see the HWTEST20 emulator-impact note above).

### HWTEST22 results (160 MHz, 40m header; 248 records from the UART log, capture agrees)

Log `esplog_20261223_152003_389.txt` plus a 6 MS/s capture (252 GPIO4 pulses, 56 s run). All verified; no failure.
Times are from issuing the command to the call returning (ROM) or WIP clearing (direct, RDSR polled).

- **64 KB block erase (ROM `SPIEraseBlock`):** blank 197.4 ms (188-211), all-FE 196.7, all-AA 195.4, only page 0 programmed
  190.3, **all-00 125.6 ms (116-140)**. The same block repeated: 117 ms. Block erase is not 16 sector erases: it is about
  7 blank sector times, and only 00 content speeds it up (about 36%).
- **Direct block erase (0xD8):** blank 194.6 ms, all-00 126.1 ms: the ROM call adds about 2.8 ms.
- **Direct sector erase (0x20), WIP:** blank 26.8 ms (25.2-29.2), all-00 22.4 ms (20.7-24.8); about 1.0 and 0.2 ms under
  the ROM call. Levels cluster at about 21/22/25 and 25/26/29 ms.
- **Direct page program (0x02), 64 bytes:** WIP lasts 67 us for all FF and 133-137 us for 00, 55 and random data, counted
  from the command. The command register stays busy about 28 us (data transfer); for erase commands 2.3 us.
- Not measured (never issued): chip erase and status register writes.

## 3. Verified facts (measured on the real chip)

- **Clock tree.** Reset clock is 52 MHz (CPU = APB). PLL is programmed with `rom_i2c_writeReg(0x67, 4, reg, val)`: (reg1 0x88, reg2 0x91) = 80 MHz,
  (0x88, 0x11) = 115.56, (0x88, 0xA1) = 173.33, (0xC8, 0x91) = 160. CPU = base, or 2x base with DPORT CLK_CTL (0x3FF00014) bit 0. Measured steps (CPU/APB):
  52/52, 80/80, 115.5/115.5, 160/80, 173.3/173.3, 231/115.5, 320/160 (the nosdk8266 README says 80 for the last one; it is 160). The PLL state **survives a
  software reset**: an image that resets while at 320 MHz hangs on the next boot, so every sweep image restores 80 MHz first.
- **Sigma-delta**: target is unsigned (density = t/256); modulator clock = APB / (prescaler + 1).
- **iCache**: 32 KB, 2 ways x 512 sets x 32 B lines. Replacement is FIFO/alternating, hits do not update it. `Cache_Read_Enable` flushes it. Reads beyond the
  1 MB flash window hit without a flash access (not modelled). `hwtest6` (80 MHz, 23 frames): 1024 straight-line GPIO4 stores take 76.75 us in IRAM and
  76.75 us in warm flash (12.79 us in emulator, due to peripheral store latency); cold flash takes 533.38 us (456.63 us miss penalty vs 486.40 us in emulator).
- **Flash refill**: with a header of 40m DIO the chip refills a 32 B line in 152 flash clocks at **APB/4** (7.58 us CS-low at APB 80 = 20 MHz, 11.7 us at APB 52).
  SCLK probing at 24 MS/s confirmed 20 MHz. A hit is 167..208 ns.
- **Flash clock registers (hwtest16, 2026-12-19, 80 MHz image)**: after the ROM boot (header 40m DIO) SPI_CTRL = `0x00E8A313` and SPI_CLOCK = `0x00003043`
  (/4). **SPI_CLOCK sets the flash clock**: 0x80000000 = 80 MHz (1.9 us refill), 0x1001 = 40 (3.8 us), 0x3043 = 20 (7.6 us), 0x70C7 = 10 (15.2 us),
  0xF1CF = 5 (30.4 us), prescaler 1 + N 1 = 20; **SPI_CLOCK = 0 = sysclk** (1.9 us). The 152 clocks per refill hold at every rate. The register written
  **last** decides: CLOCK=0 then a write of SPI_CTRL with bit 12 gives 80 MHz, with bits 11:8 = 3 gives 20 MHz, while CLOCK=0 alone (same final register
  values as the bits 11:8 case) gives 80 MHz. Whether a CTRL write also rewrites the SPI_CLOCK word was not read back.
- **Timers**: FRC1/FRC2 intervals match the model. CCOMPARE0 fires a few cycles early relative to the programmed value (10.04 us measured for 10 us after loop
  overhead). The **FRC1 interrupt only reaches the core with DPORT EDGE_INT_ENABLE (0x3FF00004) bit 1 set, FRC2 only with bit 2** (bits 3 and 4 do nothing).
  CCOMPARE (INTERRUPT bit 6) is level-like: `intclear` does not clear it, rewriting CCOMPARE0 does.
- **UART**: bit times exact (104.17 us at 9600, 8.68 us at 115200); 8N1/8E1/8O1/8N2/7N1/5N1 and inverted all decode.
- **HSPI**: MOSI bytes and clock periods exact (10.000/1.001 us); data valid half a period before the first rising edge; 50% duty.
- **I2S TX (hwtest11, 2026-12-19, 80 MHz image, 8 MS/s, 52 frames / 156 bursts)**: confirms `0x60000E00` register layout (`TXFIFO` `0x00`, `CONF` `0x08`,
  `FIFO_CONF` `0x20`, `CHAN` `0x2C`) and IOMUX func 1 on GPIO15 (`BCK`), GPIO2 (`WS`), GPIO3 (`DATA`). Base audio clock is 160 MHz:
  `BCK = 160 MHz / (clkm * bck)` (1.0000, 2.0000, 0.5000 MHz for `(10,16)`, `(5,16)`, `(20,16)`), `WS = BCK / 32`. `WS` and `DATA` transition on `BCK`
  falling edges and are sampled on `BCK` rising edges, left-justified (`RIGHT_FIRST = 0`, `MSB_RIGHT = 0`, `TRANS_MSB_SHIFT = 0`): `[31:16]` on `WS = 0`,
  `[15:0]` on `WS = 1`. All 16 words (`0x5A5A0034..0xA5A50F34`) decode 100% bit-exact in every burst. On TX FIFO underrun the last popped 32-bit word
  (`0xA5A50F34`) repeats continuously until `TX_START` is cleared. Clearing `TX_START` freezes the BCK-domain serializer mid-word; pulsing `I2S_CONF = 0xF`
  while stopped clears the FIFO and 1-word holding latch (`0`) without resetting the stopped 32-bit shift register (64 zero `BCK` rises before word 0 on cold
  boot, `leftover 0..32 bits + 32 zero rises` on restarts).
- **I2S TX via SLC DMA (hwtest12, 2026-12-20, 80 MHz image, 8 MS/s, 27 frames / 81 bursts)**: confirms `0x60000B00` SLC DMA register layout
  (`SLC_CONF0` `0x00` reset + mode `1 << 12`, `SLC_INT_RAW` `0x04` bit 16 `SLC_RX_DONE`, `SLC_INT_CLR` `0x10`, `SLC_INT_ENA` `0x0C`, `SLC_RX_LINK` `0x24`
  bit 29 start + 20-bit descriptor address, `I2S_FIFO_CONF` `0x20` bit 12 `DSCR_EN`) and the 3-word descriptor format (`[31] owner`, `[30] eof`,
  `[23:12] datalen`, `[11:0] blocksize`, `buf`, `next`). All 81 bursts completed DMA immediately (`status = 1` pulse, `0` timeouts, `0.12..0.62 us` after
  `BCK` start, matching the emulator), with exact BCK/WS clocks, falling-edge alignment, `L:0000 H:0000` pre-word, and `0xA5A50F34` underrun repeat.
- **ROM boot log** (74880 baud on both GPIO1 and GPIO2): `ets Jan  8 2013,rst cause:2, boot mode:(3,7)`, then `load 0x40100000, len 608, room 16`,
  `tail 0`, `chksum 0xc1`, `load 0x3ffe8000, len 8, room 8`, `tail 0`, `chksum 0x90`, `csum 0x90`.

## 4. Emulator changes made because of the captures (all merged)

- Clock model: separate CPU and APB clocks, PLL table, DPORT x2, fractional CPU time (`src/components/clock.c`, `E.cpu_khz/apb_khz/tpc_fp`).
  **Default reset clock is 52 MHz**; `--reset-clock 80` is for images that expect a preset clock (hand-written tests pin 80). FRC timers, watchdog, UART dividers,
  HSPI clock, sigma-delta and flash refill follow APB; CPU time and the ROM delay follow the CPU clock. See `AGENTS.md` invariant 9.
- iCache: FIFO/alternate-way replacement; flash refill at APB/4 by default for a header-40m bare image, `--flash-mhz N` overrides; `SPI0_CLOCK` sets the refill
  clock (confirmed by hwtest16).
- SPI0 flash clock (hwtest16): reset SPI_CTRL/SPI_CLOCK = `0x00E8A313`/`0x00003043` as measured (bits 22 and 13 added to SPI_CTRL; other header modes assumed to
  match), SPI_CLOCK = 0 is /1, and the register written last (SPI_CTRL or SPI_CLOCK) sets the divider (`spi0_clock_written()` in `src/components/spi0_flash.c`).
  All ten phases now give the same CS-low widths as the capture (within 0.03 us).
- I2S TX pins & pipeline (hwtest11): drives GPIO15 (`BCK`), GPIO2 (`WS`), GPIO3 (`DATA`) when IOMUX func 1 is selected via half-BCK events in
  `src/components/i2s_slc.c` (with monotonic `gpio_last_eval_tick` / `last_export_tick` clamping), models the `tx_hold` / `tx_shift` 2-stage pipeline,
  underrun repeat of the last popped word, freeze on `TX_START = 0`, and `CONF_TXF_RESET` clearing FIFO + `tx_hold` without resetting the stopped shift register.
- Sigma-delta: unsigned target, APB-based clock. HSPI timing fixes from PR 33/36.
- Timers: FRC1/FRC2 interrupts gated by DPORT EDGE_INT_ENABLE bits 1 and 2 (the watchdog was already gated by bit 0).

## 5. Open items (what is left)

1. **Captures wanted from the user**: none from the existing `hwtest` 0..17 set (all captured).
2. **Pin waveforms the emulator does not drive**: HSPI CLK/MOSI/CS on GPIO12..15 (except four-line writes, item 13), UART TX lines (decoded bytes only), I2S RX pins (GPIO12/14/13). These block direct
   waveform comparison with captures.
3. **HSPI timing differences (hwtest3)**: duplex transfers (USR_MOSI + USR_MISO + DOUTDIN) clock 32 times on the real chip (MOSI phase then MISO phase) but 16 in
   the emulator; busy time per transfer is bits + ~7.4 beats on hardware against bits + 2 in the emulator (body 3049.8 us real vs 2801.0 us emulated). The
   CS pre/post split is unknown (no CS in that capture; next capture: CLK + MOSI + CS, trigger on CS fall).
4. **GPIO timing (hwtest1)**: back-to-back writes cost 7 cycles per edge on hardware (88/86 ns) against 100..200 ns in the emulator; delay overhead
   +70..120 ns; peripheral stores with `memw` are faster on hardware than in the emulator. Not tuned.
5. **UART**: with inverted TX the real UART0 idles low for ~6 ms until reconfiguration, the emulator differs slightly (hwtest2 leftover).
6. **ROM boot log**: the emulator prints `rst cause:1, boot mode:(3,6)` and `room 16 / tail 8` for the 8-byte segment; real prints `rst cause:2, boot mode:(3,7)` and
   `room 8 / tail 0`. Additional data points on `D7`: `hwtest11` (`len 760 -> room 16, tail 8`, `len 84 -> room 0, tail 4`) and `hwtest12` (`len 952 -> room 16, tail 8`,
   `len 84 -> room 0, tail 4`). Rule guess: `room = min(len,16)`, `tail = 0` for len < 16 (needs checking for `len = 84 -> room 0`). The user said to note it only. Code: `src/rom.c` ~905..926.
7. **INTERRUPT bit 2** is pending on the real chip in the hwtest17 timeout dumps (and bit 6 stays from CCOMPARE0); the emulator shows only bit 6. Source unknown, no
   effect on the timers.
8. **Unverified inferences**: PLL register pairs (0xC8, 0x11) and (0xC8, 0xA1) (231 and 346 MHz bases), the 346 MHz and 189 MHz steps (not in the table),
   I2S `RIGHT_FIRST`/`MSB_RIGHT`/`TRANS_MSB_SHIFT` bits (inferred from `pvvx/esp8266web` `include/hw/i2s_reg.h`), I2S RX pins, SLC TX link (peripheral -> memory),
   reads past the 1 MB flash window, whether SDK images reprogram the flash divider (the APB/4 default might slow them).
9. **Minespclone**: the bundled V64ae image boots strict and identically at either reset clock. Minespclone PR 53 (flash frequency change) is a reason to
   re-run the flash-clock tests with other `FLASH_MHZ` builds; the user mentioned it but asked for nothing.
10. **CI**: the macOS job is cancelled after ~1 s on every run (also on main); not related to these changes. The repository was renamed `kouzerumatsukite/espemu`
    (it was `esp-emu-gui`); API writes need the new name.
11. **SPI0 CTRL vs CLOCK**: hwtest16 shows that the last write decides, but not whether a SPI_CTRL write rewrites the SPI_CLOCK word (a read-back
    after the CTRL write would tell). The reset SPI_CTRL bits 22 and 13 were only seen with a DIO header.
12. **hwtest12 anomalies (2026-12-20)**: in all 81 bursts across all 27 frames (all 3 BCK speeds), `w[4]` transmitted as `0x5A5A0400` (expected `0x5A5A0434`) and
    `w[5]` as `0xA5A50530` (expected `0xA5A50534`), while all other 14 words were exact; and Frame 0 Variant 1 had `lead = 34` instead of `64`. Cause unknown.

13. **HSPI four-line writes and pin functions (2026-12-25, issue #89)**: owner's NodeMCU v3 (flash ID 16405E), analyzer at 6 MS/s plus what the
    test image read back and printed. One board, one flash chip.

    | What | Board | Emulator |
    |---|---|---|
    | IO0, IO1, IO2, IO3 | GPIO13, GPIO12 (function 2), GPIO10, GPIO9 (function 4); top bit of a nibble on IO3 | same |
    | After the last bit | IO0 0, IO2 = `SPI_WP_REG`, IO3 1; IO1 0, then let go: the analyzer saw 1 after 8.0 to 8.3 us (one run 10.3) at 156 kHz and 4.0 us at 3.4 MHz | same; IO1 up after 8.6 us at 156 kHz |
    | IO1 read by the chip when `SPI_USR` clears (156 kHz) | 0 in 32 of 32 looks | same |
    | 512 bits at 80 MHz / 23, 24, 25: longest wait for `SPI_USR` | 6028, 6292, 6534 CPU cycles | 6011, 6272, 6530 |
    | Next transfer after the last bit, back to back at 156 kHz | 9.83 us | 9.94 us |
    | GPIO_IN of a pin that is not on its GPIO function | 0 | same (`--lax-gpio-in` shows the level) |
    | GPIO4, GPIO5 on function 2 | steady 0, also during HSPI and flash four-line transfers | same |
    | Flash with GPIO9 low, QE clear | RDID fails; works after 0x50 + 0x31 set QE | same (`--lax-flash-hold` ignores it); 0xFF as the answer is a guess |

    Not modelled: the FIFO is read while the transfer runs (a word can still be replaced about 2 bits before it goes out); 16 FIFO writes take 166 CPU
    cycles (emulator 66); flash reads at 80 MHz were wrong in 57 of 256 blocks of 4 KB in one run while the sound pins moved, 0 of 256 in the next four
    and always 0 with quiet pins or at 40 MHz. How long a pin that was just let go keeps its level (2 us) is a guess: the board showed only that a
    read right after the switch still sees it.

14. **HOST_INF_SEL (0x3FF00028) routing, not in the emulator (2026-12-25, issue #89)**: same board. HSPI and SPI0 sent known bits on four lines at the
    same time, with the flash's CS held high as GPIO, while these bits were flipped. Which block reached the pin:

    | Bits flipped | GPIO13 function 2 (IO0) | GPIO10 function 1 (IO2) | GPIO10 function 4 (IO2) |
    |---|---|---|---|
    | none, 20, 60, 80 | HSPI | SPI0 | HSPI |
    | 02, 22, 42, A2 | SPI0 | HSPI | SPI0 |
    | 40, 82, C0, C2 | SPI0 | SPI0 | SPI0 |
    | 62, A0, E0, E2 | HSPI | HSPI | HSPI |

    Bit 1 swaps the two blocks, bits 6 and 7 are the overlap modes, bit 5 gives HSPI the priority in them.
15. **Pin functions that the pin tables leave open or mark with "?" (2026-12-25, issue #89)**: same board; the emulator already fits. GPIO4 and GPIO5
    function 2 ("QSPI?") drive 0 and carry no SPI data, with any of the 16 routings above. Function 2 of GPIO0, GPIO3 and GPIO1 ("out? (0)") does not
    drive 0. Function 3 of GPIO2 and functions 3 and 4 of GPIO4 and GPIO5 ("inp?") drive nothing; function 3 of GPIO0 fits an input, but the board's
    pull-up is too fast to rule out that it drives 1. Functions 5 to 7 drive nothing on GPIO2, 4, 5, 10 and 13.
    The test is `QUAD_TEST=1 ./build.sh` in `kouzerumatsukite/esp32-macro-tracker`, folder `esp8266`.
    A trap: with a magnetic buzzer (a coil) between two pins, a pin that is let go shows the level of the other one. Test with nothing connected.

## 6. Gotchas for the next person

- Images 7, 8 and 14 start at the 52 MHz reset clock on purpose; all others call `set_clock(MHZ)` first. Wrong hand-set clocks look like a wrong calibration pulse.
- Do not hang an image waiting on hardware: use timeouts and signal them on GPIO4 (tests 3, 16, 17 do). A hung image shows as GPIO5 stuck high.
- Sampling at 24 MS/s aliases anything above ~8 MHz (the 20 MHz flash SCLK shows as 4 MHz). At 1 MS/s cache hits (0.17 us) are invisible; use 24 MS/s.
- sigrok `.sr` captures can be cut short by the capture-time limit (124 ms in one case); ask for at least 60..100 ms after the first frame.
- Behaviour that only exists on hardware is easy to miss in the emulator because the emulator is permissive: the FRC1 interrupt hang in hwtest17 was reproduced
  only after the gating was added. When a capture shows a hang, make the emulator hang the same way before calling it fixed.
- Memory/notes for earlier sessions are in the project memory file `hwtest-firmware`; this document supersedes it for the repo.
