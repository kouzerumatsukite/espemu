# Draft: SPI NOR flash wear and aging simulation

**Status:** design proposal only — no runtime changes.  
**Author:** CutieDot, from Kouzy's idea.  
**Date:** 2026-12-22 21:10 WITA (UTC+08:00).

## 1. Idea and motivation

An emulated flash chip should optionally age as firmware uses it: heavily
cycled sectors could take longer to program or erase, start exhibiting
occasional errors, and eventually fail. An interactive heatmap would show
which parts of the flash get hammered by the guest, rather than treating every
byte as equally healthy forever.

This would be especially useful for Minespclone's LittleFS storage experiments
(R55, sorted R64, bank-local R64), dirty-log compaction, and wear leveling. It
also complements [the separate power-cut proposal](https://github.com/kouzerumatsukite/espemu/pull/61):
a sudden interruption tests crash recovery; repeated wear tests long-term
reliability. They should be independently configurable.

**Default remains ideal flash.** Nothing changes in ordinary ESPemu runs.

## 2. What real wear does (and does not do)

NOR endurance is primarily specified in accumulated program/erase cycles per
sector. Cycling can increase program/erase effort, weaken retention and
eventually make erase/program verification fail. It is not generally correct
to assume that *every read* becomes progressively slower: SPI read transfer
time still follows the bus frequency and protocol. An optional slow or faulty
read stress mode may be useful, but it should be labelled an artificial test
rather than a calibrated NOR model.

Temperature, cycling interval, cell design, and retention time all matter.
Different sectors and even bits within the same sector can degrade
differently. The curves below are intentionally **synthetic**, not an
endurance prediction or a substitute for a particular part's datasheet and
measurements.

Reference: [Infineon AN99121, NOR flash endurance and data retention](https://www.infineon.com/assets/row/public/documents/10/42/infineon-an99121-practical-guide-to-endurance-and-data-retention-applicationnotes-en.pdf)
and [Infineon NOR flash FAQ](https://community.infineon.com/t5/Knowledge-Base-Articles/NOR-Flash-FAQs/ta-p/255345).

The first [HWTEST18 physical timing run](HWTEST18_FLASH_TIMING.md) now
provides real ROM-call latency distributions for one NodeMCU flash device.
Its bimodal erase times and FF/non-FF program difference are not evidence of
wear by themselves; keep aging and fresh-device timing calibration separate.

## 3. Model per physical sector

For common ESP8266 SPI NOR geometry, use 4 KiB physical erase sectors. Derive
the actual count from the configured flash size. A 4 MiB image has 1024 sectors.

| Metric/state | Suggested meaning |
| --- | --- |
| Erase attempts | Increase for every accepted sector erase, even a torn or failed attempt. Do not count rejected/protected commands. |
| Erase successes | Increment only when the full erase succeeds. |
| Program attempts/bytes | Count accepted requested operations and bytes intersecting each sector separately. Track bytes actually applied as well. |
| Reads/bytes | Optional access statistics, not an endurance counter. Distinguish iCache refill/PROGMEM from direct flash reads if useful. |
| Endurance threshold | Seeded variation per sector; configurable nominal limit and spread. |
| Permanent defect map | Stable sparse cell faults (stuck-at-0/1), allocated only when needed. |
| Erase/program latency and errors | Derived from deterministic wear profile and fault history. |

A block or chip erase updates each covered sector. A page program crossing a
logical address boundary accounts for the physical destination(s), including
the controller's page-wrap rule. ROM HLE writes spanning pages must not double
count with the SPI0 path. WREN, status reads, ordinary reads and rejected
operations do not wear flash.

Baseline host RAM estimate: a single 32-bit erase-attempt counter costs 4 KiB
for 4 MiB flash; four 32-bit counters cost 16 KiB. Additional detailed metrics,
thresholds and defect maps are optional host allocations, **not guest RAM**.
Use checked/saturating counters and bounds validation.

## 4. Proposed aging profile

Use a reproducible PRNG seed and seeded per-sector thresholds. Define normalized
wear as `erase_attempts / endurance_threshold`. The following thresholds are
illustrative settings for a stress profile, not manufacturer guarantees.

| Stage | Illustrative normalized wear | Effect |
| --- | ---: | --- |
| Fresh | 0–0.5 | Baseline program/erase timing; no injected faults. |
| Worn | 0.5–0.9 | Gradually longer program/erase operations. |
| Degraded | 0.9–1.0 | Increased timing variance; rare incomplete program/erase or verify failures. |
| Failed | >=1.0 | Seeded persistent defective cells; some requested operations fail. |

Suggested configurable parameters: nominal cycle budget, sector threshold
spread, latency multiplier curve, transient error rate, defect severity,
retention model and seed. Use a small accelerated limit (e.g. dozens of cycles)
for tests; use a part-specific nominal value only after validation. Optionally
pre-age a selected region without touching the underlying bytes, so recovery
tests can reach the interesting boundary immediately.

NOR constraints for faults:
- A successful program can only clear 1 bits to 0; an incomplete program
  leaves some intended zero bits at 1.
- A failed erase may leave some bits at 0; a worn sector need not become
  uniformly unreadable.
- Sparse permanent defects survive resets. Retention corruption, if enabled,
  is a separate deterministic-time model, not an accidental side effect of
  every read.
- Return failure via supported HLE return values or chip-specific status
  behavior; do not invent a status bit for all generic chips. Firmware should
  be able to detect failures through read-back and verification.

## 5. Timing and integration

The current [SPI0 flash implementation](../src/components/spi0_flash.c)
provides shared program/erase helpers and applies flash changes immediately.
The [chip command layer](../src/components/spi_flash_chip.c) models WEL,
protection, page wrapping and SPI modes; ROM HLE calls may use the helpers
directly. Existing idealized program/erase behavior must stay byte-identical
when wear simulation is off.

A sensible staged implementation:

1. **Telemetry only.** Centralize accepted mutation accounting. No timing or
   fault changes; expose aggregate/per-sector counts and save the heatmap.
2. **Opt-in failure injection.** Add the deterministic sector threshold and
   defect model. Ensure ROM calls, MMIO SPI commands and the power-cut test
   agree on exactly which mutation was applied and counted.
3. **Opt-in timing.** Model pending program/erase operations, completion time
   and status/WIP behavior using emulated time (not host wall time).
   SPI reads still follow normal bus clocks. The ROM HLE path must correctly
   wait or return according to real API semantics; the scheduler must still
   handle watchdog, timers and resets. Measure a real flash part before
   claiming calibrated latency.
4. **Optional deeper accuracy.** If a future pin-driven flash model actually
   samples CS#, CLK and IO0–IO3, reuse the same aging/storage backend. Do not
   make pin-level emulation a prerequisite for wear metrics.

A power cut during an in-progress erase counts an attempt but not a success;
it must preserve exactly the partially modified bytes and the updated wear
history, cancel pending work, and clear volatile controller state on reboot.
No second successful erase should be credited on recovery unless firmware
actually performs another erase. The [power-cut PR](https://github.com/kouzerumatsukite/espemu/pull/61)
provides deterministic byte-prefix interruption; a future latency model can
also support interruption at modeled elapsed program/erase time. Avoid
combining unrelated behavioral changes in one PR.

## 6. Persistence and reproducibility

Persist aging metadata separately from the raw guest flash image so the
existing .bin/.flash formats remain compatible. Proposed versioned sidecar
includes flash size/sector geometry, profile, seed, per-sector counters and
permanent defects. One coherent checkpoint must tie wear metadata to the exact
flash revision; a mismatch must be detected rather than silently aging an
unrelated image. Power cycling keeps wear; loading a new clean chip resets it
unless a matching aged sidecar is explicitly supplied. Erasing content is not
the same as restoring a new chip's endurance.

Browser WASM could export/import a flash+wear bundle and optionally retain it
locally; native CLI could use explicit sidecar paths. Use the same portable
seed/generator and defined event ordering in both; a reproducible test route
should yield identical flash bytes, event logs and wear counters on both.
No changes to a user's physical board or existing saved-world file.

## 7. Flash Inspector / heatmap mock-up

```text
Flash Inspector | ESP8266 | 4 MiB | 1024 × 4 KiB sectors
Mode [ Off | Count only | Aging ]    Seed [ 42 ]
Endurance [          100 ]  (accelerated synthetic stress)
[ Export CSV ] [ Save aged flash ] [ New virtual chip ]

Color: [fresh] [worn] [degraded] [failed]
      firmware          LittleFS            other
     ┌──────────┬────────────────────────┬─────────┐
     │··········│░░░░▓▓░░░░████░░░░░░░░░│·········│
     │··········│░░░▒▒░░░░░▓▓▓░░░░░░░░│·········│
     └──────────┴────────────────────────┴─────────┘
Hover: 0x002A0000 | sector 672 | erase 87/100 attempts
       program bytes 122,880 | latency ×1.7 | errors 1
```

Actual geometry in a grid: 32×32 cells for a 4 MiB flash. Linear address view
and a selectable legend; do not assume the LittleFS partition address.
Show separate overlays for erase cycles, programmed bytes, read traffic,
latency, errors and permanent defects. Use absolute counts and percent of
the stress budget; a heavily read but rarely erased firmware sector should
not look worn merely because it is hot in the access view.

Other useful summaries: max/mean/p95 erase attempts, hottest sectors,
distribution/imbalance, total physical erase/program bytes, failed operations,
and the address range of each declared partition. Timeline and CSV/JSON
exports make the results usable in Python benchmarks. Count-only mode is
useful even if the aging model never ships.

## 8. Minespclone experiments

Replay identical deterministic routes, edit counts, save/compaction events,
flash capacity, LittleFS configuration and RAM budget for R55 and R64.
Compare workload counters first, then use identical aging seeds/profiles
at matched logical workload:

| Measurement | Why |
| --- | --- |
| Physical program bytes and sector erase attempts per acknowledged edit | Write amplification; not just logical saved bytes. |
| Max and p95 erase count, time to first degraded sector | Localized wear and wear leveling. |
| Program/erase tail latency; load/save and frame-time p95/max | Does an aging device hurt playability? |
| Failed writes/erases, recovery time, acknowledged edits lost | Reliability, not just capacity or average FPS. |
| Behavior across power cuts and cold reboots | Recovery correctness on aged flash. |

Use disposable images and compare against a pristine baseline. A synthetic
profile can expose code bugs and compare workload concentration but cannot
predict years of field lifetime.

## 9. Acceptance tests (before any default behavior changes)

- Exact off-mode regression, including native/WASM Minespclone boot and output.
- Known writes and erase-block/chip erase verify sector counts, NOR bit rules,
  rejected commands, page wraps, overflow and bounds.
- Same seed + same image + same trace produces byte-identical aging telemetry
  and fault output; different seed can vary defect placement.
- Repeated reset, power cut at before/during/after boundaries, and fresh-process
  recovery preserve matching wear+flash state and never repeat an operation
  without firmware requesting it.
- Verify no accidental slowdown or immediate errors below the fresh threshold.
- Aging-enabled WIP/timing tests check scheduler, watchdog, reset cancellation,
  ROM and SPI0 consistency.
- Export/import reconstructs counters and defect maps; corrupted/mismatched
  sidecar is rejected safely.
- Real LittleFS workload retains every acknowledged edit until the modeled
  device actually fails; report worst-case behavior and error semantics
  explicitly. Calibrate timing/retention against hardware as a separate task.

**Recommended first step:** count-only sector telemetry and the Flash Inspector
heatmap. It is immediately useful for R55/R64 and independent of speculative
wear curves. Then add deterministic faults and timing as opt-in experiments.
