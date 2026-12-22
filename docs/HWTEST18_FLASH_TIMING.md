# HWTEST18: first physical ESP8266 flash timing run

**Measured by Kouzy; decoded and documented by CutieDot.**

**Date:** 2026-12-23 06:56 WITA (UTC+08:00), 2026-12-22 22:56 UTC.

This is **one real board, one run**, not a universal NOR specification.
The 1 MiB verification passed, and all 8,448 operation pulses agree with the
UART cycle counters. These data are useful for an optional ESPemu ROM-call
latency profile; they do not by themselves separate flash-chip busy time
from SPI transfer, status polling, ROM overhead or GPIO overhead.

## Configuration

| Item | Observed |
| --- | --- |
| Board | NodeMCU, ESP8266, onboard USB UART; exact flash package marking not checked |
| JEDEC ID | `0x16405E` as printed by HWTEST18 (`0x16` density, 4 MiB) |
| Firmware | `hwtest18-patterns-160mhz-40m.bin`, 2,560 bytes, from [HWTEST18 PR #63](https://github.com/kouzerumatsukite/espemu/pull/63) |
| CPU/APB | Configured 160/80 MHz; LA timings agree closely with 160 MHz CCOUNT conversion |
| Flash header | DIO, 40 MHz request; **actual SPI command clock was not measured** |
| UART | 115200 baud |
| Tested interval | `0x100000..0x1FFFFF`, exactly 1 MiB, 256 sectors of 4 KiB |
| Pre-existing contents | Unknown before first erase; newly written patterns retained afterward |
| Logic analyzer | 6 MS/s, 8 digital channels, Sigrok .sr, 126,571,520 samples (21.095 s) |
| Result | PASS: all 1,048,576 bytes of the test range verified |

See [probe build, arm sequence and safety precautions](../examples/hwtest/FLASH_LATENCY.md).
This deliberately overwrites the OTA range on a test board, not LittleFS.
Do not run against an unverified partition layout.

## Physical measurement

The expected GPIO4 timing marker was found on **recorded LA D6**, not
on suggested LA D1. LA D0 was 0 throughout; LA D1 was almost always high
with isolated single-sample low glitches. We do not assume the physical
wiring mapping from these observations alone. D6 was unambiguous:
exactly 8,448 complete positive pulses, in this order:

- 256 erase calls, then approximately 100.07 ms between phases.
- 4,096 program calls, then approximately 123.46 ms between phases.
- 4,096 read/verify calls.

The first rise was at sample 16,715,071, the last fall at 99,839,214;
13.8540 s elapsed across the calls and intervening gaps. The analyzer
sample period is 1/6 µs; each UART measurement is the firmware's unsigned
CCOUNT difference divided by 160 cycles/µs. The missing GPIO5 reference
pulse does not prevent decoding because operation counts, gaps and both
independent timing measurements agree.

| ROM operation | Count | LA minimum | LA mean | LA maximum | UART mean |
| --- | ---: | ---: | ---: | ---: | ---: |
| Erase 4 KiB | 256 | 26.158 ms | 42.572 ms | 61.984 ms | 42.570 ms |
| Program 256 B, aggregate | 4,096 | 327.83 µs | 529.10 µs | 618.50 µs | 528.96 µs |
| Read 256 B | 4,096 | 78.17 µs | 78.32 µs | 78.33 µs | 78.21 µs |

The total blocking time (UART means × counts) is approximately 10.898 s
erase, 2.167 s program, and 0.320 s read. The read payload rate during
the ROM calls alone is about 3.12 MiB/s, not application throughput.
The read/verify loop also compares every word and waits between calls.

### Bit-density effects

Each 256-byte page is written with a repeated byte. Index `p` (zero-based
within the program phase) maps to pattern `(p + p // 16) % 4` in FF, FE,
AA, 00 order; each pattern appears exactly 1,024 times, rotated across
sector/page positions.

| Pattern | Bits requested 1→0 per byte | LA mean (µs) | p50 | p95 | p99 | max | UART mean (µs) |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| FF | 0 | 328.11 | 328.17 | 328.17 | 328.17 | 328.33 | 327.98 |
| FE | 1 | 594.49 | 594.33 | 595.83 | 597.33 | 598.83 | 594.36 |
| AA | 4 | 595.69 | 594.50 | 600.33 | 603.03 | 606.50 | 595.56 |
| 00 | 8 | 598.10 | 597.33 | 606.33 | 612.50 | 618.50 | 597.97 |

The main jump is from the all-FF request to a request that changes at least
one bit (about 1.81×). FE to 00 changes the mean by only about 3.61 µs
(0.61%), despite eight times as many intended bit changes. The upper tail
also gets wider. This is **not** a linear per-zero-bit latency.
We cannot tell whether the ROM skipped some physical programs or whether
the flash device itself took a faster path; 6 MS/s cannot reliably decode
a flash bus running at tens of MHz. The FF value is the measured total
API call time, not proven zero-data WIP time.

![Measured erase and program latency distributions](../evidence/hwtest18/hwtest18-physical-timing.png)

### Erase timing is bimodal

Mean 42.572 ms conceals two strong populations around 28 and 59 ms, with
some intermediate values. Out of 256 sectors, 124 were below 30 ms and
114 were at or above 55 ms (18 between). Percentiles:
p05 27.976 ms, p25 28.244 ms, p50 30.964 ms, p75 59.079 ms,
p95 59.411 ms, p99 59.702 ms. The range is 26.158–61.984 ms.
The cluster assignment changes with sector index; late sectors tended to
be in the faster population. **The pre-erase data is unknown.**
Prior contents/erase state is a plausible explanation, not a verified
wear or address-dependent mechanism.

Next controlled checks on the same test board:

1. Repeat the probe once on the retained known FF/FE/AA/00 pattern;
   compare sector-by-sector erase distributions. One more overwrite is
   deliberate and separately armed.
2. Compare an initially erased sector, all-zero sector, and known mixed
   density sectors, with identical geometry, CPU, flash header and
   temperature. Use a minimal selected-sector probe for repeatability.
3. If safe and available, use faster bus capture to isolate actual
   PP/SE commands, status polling and busy duration. Probe both header
   variants and CPU speeds only after recording the actual bus clock.

## Calibration recommendation (not implemented)

- Keep ideal flash as the default; offer a named, explicit measured-ROM
  timing profile for this board. Treat these values as preliminary.
- Use approximately 328 µs for an all-FF aligned 256-byte ROM write
  request, 594–598 µs for the three sampled non-FF patterns, and
  78.3 µs for an aligned 256-byte ROM read in this configuration.
  Do **not** extrapolate the full API measurements linearly to byte counts,
  mixed pages or SPI0 chip WIP before additional measurement.
- Use observed erase distribution bounds and both populations for
  exploratory sensitivity analysis (e.g. 28 ms and 59 ms scenarios),
  not a rule mapping pre-erase data or wear to timing yet.
- Charge only the intended waiting time once: bare-metal SPI-controller
  timing and HLE ROM calls must not double-count command/poll/transfer
  costs. Maintain simulation scheduler, watchdog and power-cut behavior;
  no default timing or persistence changes are made by this report.
- For LittleFS/R55/R64 comparisons, retain per-edit program/erase/read
  counts, report equal actual peak RAM, and recompute latency
  distributions after calibration. These real measurements are not a
  direct replacement for LittleFS end-to-end timings.

## Reproduction and evidence

The [full per-pulse CSV](../evidence/hwtest18/hwtest18-physical-pulses.csv)
contains the phase, per-phase operation index, flash address, pattern,
rising/falling sample indices, and calculated duration in microseconds.
The [timing chart](../evidence/hwtest18/hwtest18-physical-timing.png)
shows the sector erase distribution and per-pattern program box plots.

The [derived D6 pulse widths](../evidence/hwtest18/20261223-node-mcu-16405e-160mhz-40m-pulses.csv)
are integers in 6 MHz analyzer samples, ordered by operation. No private
UART boot banner or original raw capture is included. For a zero-based
row index, rows 0–255 are erase, 256–4351 program, 4352–8447 read;
duration in microseconds = samples / 6; address = `0x100000 + index *
operation_size` where index is reset for each phase. The source input
was a Sigrok .sr archive with one byte per sample and the raw chunks
sorted by numeric suffix, not lexical order. On D6, subtract each
rising-edge sample index from the following falling-edge sample index.
The long phase gaps were used as corroboration of the fixed counts.

Reproduce averages from the compact evidence data using only Python's
standard library (from repository root):

```sh
python3 - <<'PY'
import csv, statistics
p = 'evidence/hwtest18/20261223-node-mcu-16405e-160mhz-40m-pulses.csv'
with open(p, newline='') as f:
    w = [int(r['duration_samples']) / 6 for r in csv.DictReader(f)]
assert len(w) == 8448
for label, values in [('erase', w[:256]), ('program', w[256:4352]),
                      ('read', w[4352:])]:
    print(label, len(values), min(values), statistics.mean(values), max(values))
p = w[256:4352]
for k, label in enumerate(('FF', 'FE', 'AA', '00')):
    values = [v for i, v in enumerate(p) if (i + i//16) % 4 == k]
    assert len(values) == 1024
    print(label, statistics.mean(values))
PY
```

UART summary (counts and CCOUNT cycles; min, mean, max):

| Operation | Count | min | mean | max |
| --- | ---: | ---: | ---: | ---: |
| ERASE | 256 | 4185077 | 6811248 | 9917089 |
| PROGRAM | 4096 | 52448 | 84634 | 98934 |
| PROGRAM_FF | 1024 | 52448 | 52477 | 52511 |
| PROGRAM_FE | 1024 | 95038 | 95097 | 95802 |
| PROGRAM_AA | 1024 | 95044 | 95289 | 96998 |
| PROGRAM_00 | 1024 | 95052 | 95675 | 98934 |
| READ_VERIFY | 4096 | 12513 | 12513 | 12514 |

The emulator's functional tests establish correct data and canary preservation,
not physical timing. No power-interruption, temperature, wear endurance, or
cross-device timing has been established by this run.
