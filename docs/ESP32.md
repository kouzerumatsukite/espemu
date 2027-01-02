# Classic ESP32 runner (`build/esp32emu`)

`esp32emu` runs firmware for the classic ESP32 (Xtensa LX6, PRO CPU) and counts its CPU cycles
with a cost model, so a profile shows where cycles go: per function, per instruction address,
and per call stack. It is a separate program from the ESP8266 emulator and shares no code with it.

```sh
make esp32                                  # build/esp32emu
build/esp32emu --ms 3000 --cpenable --prof prof.txt --prof-folded stacks.txt firmware.elf
build/esp32emu --print-cycle-model          # the cost table in use
```

The web UI's ESP32 mode and `scripts/profile_esp32.py` run Espressif's `esp-emu` (WASM in the
browser, the native binary on the desktop). That emulator runs ESP-IDF/FreeRTOS firmware with its
peripherals and audio, but its timing is not a cycle model. `esp32emu` is a separate interpreter
written here; it uses no code or timing from `esp-emu` or QEMU, and every cost it charges is in its
own table, to be checked against a board with HWTEST23.

## Starting it from the other front ends

- **CLI:** `build/esp8266emu --chip esp32 --flash IMG --symmap ELF --line-profile FILE --max-seconds S` starts
  `build/esp32emu` (next to the ESP8266 binary) with the equivalent options (`--flash`, `--symmap`->`--elf`,
  `--line-profile`->`--prof-lines`, `--max-seconds`->`--ms`); esp32emu's own options (`--prof`, `--prof-folded`,
  `--cpenable`, ...) pass through. Other ESP8266 options are refused by name, and `--gui` points to the web UI.
- **Web UI:** with the chip selector on ESP32, run `gui/server.py` and use the *ESP32 cycle profile* card: pick an
  image (flash image, app image or ELF), optionally an ELF for symbols, the emulated time and a start symbol, then
  Run. It shows the per-function table with stalls by cause and downloads the call stacks (folded format).
  The server API is `POST /api/esp32/profile?ms=&cpenable=&from=&flash_mhz=&elf=<sha from /api/elf>` (body = image)
  and `GET /api/esp32/status`. It needs `make esp32`.
- **SDL GUI:** ESP8266 only; esp32emu has no display yet.

## What runs

- **Images:** a whole flash image (bootloader at 0x1000, partition table at 0x8000), an app image
  (`0xE9...`, placed at 0x10000) or an ELF. The loader does what the ESP-IDF second-stage
  bootloader does for the app: copies the RAM segments, maps the DROM/IROM segments through the
  flash MMU, turns the cache on and enters the app at 80 MHz as if called with CALLX8. The
  bootloader itself is not run.
- **Bare-metal firmware** that uses the ROM functions in `src/esp32/rom32.c` (ets_printf,
  ets_delay_us, ets_update_cpu_frequency_rom, SPIRead/SPIWrite/SPIEraseSector, rom_i2c_writeReg,
  uart_tx_one_char, uart_rx_one_char, memcpy/memset, ...). A call to any other ROM address stops the run with its
  address. ESP-IDF / Arduino-ESP32 apps need FreeRTOS, interrupts and many more ROM functions and do
  not run yet.
- **Minespclone `nosdk32`** (V64fn) boots: clock switch to 240 MHz, LittleFS mount, TFT init over
  VSPI, then the TFT menu loop. Its first float instruction stops the run with
  Coprocessor0Disabled unless `--cpenable` is given (see Findings).

## CPU model

ISA options of the ESP32 core: code density, zero-overhead loops, extended L32R, MAC16 (ACC, M0..M3), MUL16, MUL32
(+ MULUH/MULSH), DIV32, NSA/MIN/MAX/SEXT/CLAMPS, booleans, single-precision FPU, 64 windowed AR
registers with window overflow/underflow exceptions (handlers run as real code in the emulated ROM,
`src/esp32/rom/vectors.S`), MOVSP, S32C1I, thread pointer, 32 interrupts at levels 1..5, debug (6),
NMI (7), three CCOMPARE timers. Two cores (below). Not modelled: TLB/MPU.

DIV0.S, NEXP01.S, MADDN.S, DIVN.S and the other division/square-root helper instructions run with
the timing of the real sequence, but their exact bit results are not public: the final DIVN.S of a
`__divsf3` / `__ieee754_sqrtf` sequence returns the IEEE quotient / root of the operands that
MKDADJ.S / MKSADJ.S saw. The intermediate registers hold close approximations.

### Two cores

The APP CPU (PRID 0xABAB; the PRO CPU reads 0xCDCD) starts in reset. Firmware releases it the way ESP-IDF does:
`ets_set_appcpu_boot_addr(entry)`, then `DPORT_APPCPU_CTRL_B` (0x3FF00030) CLKGATE_EN, `_C` (0x3FF00034) RUNSTALL off,
and a pulse of `_A` (0x3FF0002C) RESETTING; the falling edge starts the core at the boot address in `_D` (0x3FF00038)
with window 0, `PS` as after reset and CCOUNT restarting at 0.

`smp32.c` keeps one interpreter: `X` / `XE` always hold the running core and the other one is parked, so everything that
reads `X` (interpreter, ROM functions, profiler) is unchanged. The cores take turns in slices of `XE.smp_quantum` cycles
(default 32); the core that is behind in time runs until it has caught up with the other plus one quantum. Memory,
peripherals, the flash cache, the peripheral bus and the clock are shared; registers, scoreboard, CCOMPARE timers, time
and cycle counters are per core. While the APP CPU is in reset nothing is copied, so single-core runs cost nothing. A
core in `WAITI` with no interrupt of its own that can wake it sleeps to the end of its slice instead of halting the run
(the other core may raise one). `x32_core_intpend(core)` returns the INTERRUPT bits of either core for the interrupt
matrix; `x32_core_cycles` / `x32_core_insns` give per-core counters.

Per-core pieces that are still shared and need their own thread: the flash MMU/cache (each core has its own table and cache
on silicon), the interrupt matrix (routing by source and core), and the profiler (one call-stack per core;
`x32_prof_set_core` is called on every switch).

## Checking the core against a reference

`tests/esp32/difftest` runs about 150 instruction classes over seeded pseudo-random and edge-case operands (integer,
shifts, MUL/DIV, MAC16 with all halves and the load forms, FPU incl. NaN/denormal/saturating conversions, loops, windows
with CALL4/8/12 overflow and underflow, S32C1I, branches, loads/stores) and prints one hash per class. The same
RAM-only image runs on Espressif's QEMU `esp32` machine as the second-stage bootloader, and the output is identical:
`difftest.golden` is the QEMU output, checked by `tests/test_esp32.py`. To compare again (or after a change):

```sh
QEMU_XTENSA=/path/to/qemu-system-xtensa tests/esp32/difftest/run.sh              # all classes
QEMU_XTENSA=... tests/esp32/difftest/run.sh "-DSEED=7 -DONLY=t_fdiv -DVERBOSE"   # other operands, one class, every result
```

What this settled (QEMU is the reference; it has not been compared with silicon): `RSR ACCHI` sign-extends the 8-bit
accumulator top; `LDINC` / `LDDEC` update the pointer first (`as += 4` then load, `as -= 4` then load); `UTRUNC.S` of a
negative value is the signed truncation (`-1.6 -> 0xFFFFFFFF`, saturating at `0x80000000`); `MSUB.S` keeps the sign of a NaN operand.
QEMU's two-core run of `tests/esp32/smptest` is not deterministic, so that test has fixed expectations instead.

## Cycle model

Every instruction issues in one cycle. On top of that (all values in `struct x32_costs`,
`src/esp32/esp32.h`, changeable with `--cycle-model FILE`):

| Cost | Default | How it applies |
| --- | ---: | --- |
| `load_lat` | 2 | load result ready 2 cycles after issue: 1 stall if the next instruction uses it |
| `mul_lat`, `mulh_lat` | 2 | MULL / MUL16 / MULUH / MULSH result latency |
| `div_cycles` | 12 | QUOU / QUOS / REMU / REMS total |
| `fp_lat`, `fp_load_lat`, `fp_div_lat` | 4, 2, 4 | FPU result latencies |
| `taken_branch`, `jump`, `jumpx`, `call`, `callx` | 2 each | refetch after a taken branch, J, JX/RET/RETW, CALLn, CALLXn |
| `loop_insn`, `loop_back` | 1, 0 | LOOP itself, and the jump back at LEND (zero overhead) |
| `exc_entry`, `rfe` | 3, 2 | entering a vector (window exceptions too), RFE/RFWO/RFWU/RFI |
| `iram_load` | 1 | data load from IRAM (instruction bus) |
| `dport_load` | 2 | load from DPORT 0x3FF00000..0x3FF3FFFF |
| `periph_load_apb` | 4 | load from an APB peripheral, in APB cycles (waits for earlier stores first) |
| `periph_store_apb` | 2 | bus time of a peripheral store, in APB cycles; a store or MEMW during it waits |
| `cache_size`, `cache_ways`, `cache_line` | 32768, 2, 32 | PRO CPU flash cache (LRU) |
| `cache_hit`, `cache_hit_data`, `cache_miss` | 0, 0, 8 | extra cycles of an instruction-fetch hit and of a data-load hit; fixed cycles of a refill on top of the SPI read |
| `rtcf_load`, `rtcs_load_apb`, `rom_load` | 1, 4, 0 | load from RTC FAST (cycles), RTC SLOW (APB cycles, waits for earlier peripheral stores), ROM |
| `psram_mhz`, `psram_miss`, `psram_wb` | 40, 8, 0 | PSRAM SPI clock, fixed cycles per PSRAM transfer, 1 = write-back/write-allocate instead of write-through |
| `rom_call`, `rom_printf_char` | 20, 30 | C-implemented ROM functions |

A register read waits until the register is ready (a scoreboard over the 64 physical AR, 16 FR and
the booleans), so dependent chains cost more than independent ones. A cache refill reads one line
over SPI at the image header's mode and clock: command, address and mode bits, dummy clocks, data,
for example 152 flash clocks for DIO at 40 MHz (912 CPU cycles at 240 MHz) and 84 for QIO.
`--flash-mode` / `--flash-mhz` override the header. UART0 TX drains at the baud rate set in CLKDIV,
SPI2/SPI3 transfers are modelled by `src/components/esp32_spi.c` (see "SPI, I2S and DMA").

**Board measurements (v4 `hwtest_all`, 2026-12-31).** The table above shows the 80 MHz defaults, taken from a real classic
ESP32 board; a second table applies when the CPU clock is 160 MHz or more (`name@240` in a `--cycle-model` file, a plain name sets
both). The two are different, not scaled, because many costs are a mix of CPU-domain and APB-domain (80 MHz) cycles:

| Cost | 80 MHz | 240 MHz | Cause |
| --- | ---: | ---: | --- |
| `taken_branch` | 4 | 7 | fixed refetch plus part of it in APB time |
| `iram_load` | 7 | 12 | data load over the instruction bus |
| `cache_miss` | 16 | 51 | refill is about 4.0 us in both (322 vs 965 cycles) |
| `rtc_load_ns`, `rtc_store_ns` | 600, 500 | same | RTC registers and RTC SLOW memory cost time, not cycles |

Cache: line 32 B and capacity 32 KB are confirmed (`lin_cap_lines` hits up to 32 KB, misses at 64 KB). The associativity is
**not** known: the board's per-access and associativity probes read flat for an unexplained reason. **Still inferred** (no board
data): `fp_div_lat`, `loop_insn`, `loop_back`, the split of `exc_entry` / `rfe` (only syscall entry and round trip are measured),
`cache_ways`, `rom_call`, `rom_printf_char` and all PSRAM values (the test board has no PSRAM). **Not modelled:** `quou` with
small operands takes 4 cycles on the board, `flash_add` at 240 MHz reads 0.25 cycles, the I2S raw flags stop at 0x38 and the SPI DMA
interrupt flag stays 0. `tools/esp32_cycle_compare.py BOARD.log EMU.log` lists the remaining differences (about a third of 255 rows
differ by a cycle or more, most of them the contention rows and a few 240 MHz memory rows).

## Watchdog and resets in `esp32emu`

`esp32emu` does what the chip does on a reset: it prints the ROM banner (`ets Jun  8 2016 ...`, `rst:0x7 (TG0WDT_SYS_RESET),boot:0x13
(SPI_FAST_FLASH_BOOT)`, `configsip` ... `mode:DIO, clock div:2`), loads the app again, and starts it at its entry with CCOUNT at 0
(the ROM and the second-stage bootloader are not run; flash contents come from the image again). Causes: TIMG0/TIMG1 and RTC
watchdogs (`rst:0x7`, `0x8`, `0x9`, `0xb`, `0xd`, `0x10`) and the software reset bits. `ets_get_reset_reason`-style ROM calls return the cause.
`--wdt off` ignores watchdog resets (default on, like every accuracy model).

The state the bootloader leaves is "watchdogs off", the emulator starts there. A DPORT_PERIP_RST_EN pulse on the timer group
(bit 13/15) puts that group back to its reset state, and the reset value of `TIMG_WDTCONFIG0` has flash-boot mode on
(`WDT_FLASHBOOT_MOD_EN`, bit 14): the watchdog runs without `EN`, stage 0 resets the system after `WDTCONFIG2` = 26,000,000 APB ticks
(about 0.33 s at 80 MHz). That is what the first board run of `hwtest_all` hit (see the HWTEST25 timer test): `tests/fixtures/hwtest_all_v1_wdt_reset.bin`
is that image and `tests/test_esp32.py` checks that it reboots with `rst:0x7` over and over, as the board log did, and that `--wdt off` lets it finish.
The timeout of a reset group is the register's reset value (from the register description, not measured).

## SPI, I2S and DMA

`src/components/esp32_{spi,i2s,dma}.c` model SPI2 (HSPI, `0x3FF64000`), SPI3 (VSPI, `0x3FF65000`), I2S0/I2S1
(`0x3FF4F000`/`0x3FF6D000`) and the linked-list DMA (`lldesc_t`) they share. They are `x32_dev_t` devices registered
in `x32_dev_init_all()`: time is `XE.tick`, APB cycles convert with `x32_apb_ticks()`, descriptors and buffers are
read and written with `x32_dma_read/write`, and interrupts use `x32_irq_set()` with the ETS sources SPI2/3 DMA = 22/23
and I2S0/1 = 25/26 (the DPORT map registers route them). SPI0/SPI1 (flash) stay with the cache model.

- **SPI master:** command, address, dummy, MOSI and MISO phases; `CLK_EQU_SYSCLK` and the `CLKDIV_PRE`/`CLKCNT_N` divider
  ((pre+1)(n+1) APB cycles per bit); 1/2/4-bit data widths; full duplex (`DOUTDIN`); CS setup/hold clocks; byte and
  bit order; W0..W15 buffer; DMA with out/in links (descriptor owner bit returned, `OUT_*`/`IN_*` interrupt raw/status,
  `SPI_TRANS_DONE`). `SPI_USR` stays set for the whole transfer: `ESP32_SPI_START_APB` (6) APB cycles of start latency plus
  the bits, plus 24 more with DMA. Both latencies are inferred, not measured. Bytes reach the slave (a display) with their own
  start tick; the bytes of a transfer are processed when it starts and the completion at its end.
- **I2S:** TX and RX with DMA, a 64-word FIFO that is refilled from the descriptors as words leave, `I2S_CLK` = 160 MHz or an APLL
  frequency set by the host, divided by `N + B/A`, then by the BCK divider; a word takes `bits_mod * samples_per_word * BCK`.
  `OUT_EOF`/`OUT_TOTAL_EOF`/`IN_SUC_EOF` interrupts, TX underrun. Not modelled: LCD, camera and PDM modes, mono word
  packing, MSB-shift/right-first options, APLL register values (the host sets the frequency). The interrupt bit order is from
  `i2s_struct.h` and unchecked on a chip.
- **Display:** `--tft-spi hspi|vspi --tft-controller ili9341 --tft-size 240x320 --tft-dc 2 --tft-cs 5 [--tft-offset X,Y] [--tft-out x.png]`
  feeds the data bytes of that bus into the ESP8266 emulator's `tft_spi` model, gated by the CS GPIO and split into command/data by the DC GPIO as they
  read when the transfer is started. There is no GPIO matrix yet, so pins are the plain GPIO numbers you give.
  Tested without firmware in `tests/esp32_spi_display.c` and `tests/esp32_periph.c`; no ESP32 firmware that drives a TFT has run yet.

## Memory and cache

Source: `src/esp32/mem32.c` (address decode, per-region costs) and `src/esp32/cache32.c` (cache, flash MMU, PSRAM).

- **Address map** (TRM 1.3): ROM0/ROM1, SRAM0 (192 KiB, instruction bus), SRAM1/SRAM2 on the data bus, SRAM1 again on the
  instruction bus with the word order reversed (`0x400A0000..`), RTC FAST at `0x3FF80000` / `0x400C0000`, RTC SLOW at
  `0x50000000`, flash through the cache at `0x3F400000` (data) and `0x400C2000..0x40BFFFFF` (instructions), PSRAM at
  `0x3F800000`, DPORT/APB at `0x3FF00000` and the AHB alias at `0x60000000`. The instruction-bus views accept only 32-bit
  accesses (LoadStoreError otherwise, as on the chip).
- **Flash MMU** (from ESP-IDF `soc/mmu.h`): PRO table at `0x3FF10000`, APP table at `0x3FF12000`, one 32-bit entry per
  64 KiB page, bit 8 = invalid. Entries 0..63 map `0x3F400000`, entries 64..255 map the instruction bus from `0x40000000`
  (so `0x400D0000` is entry 77). An access through an invalid entry raises LoadProhibited / InstrFetchProhibited.
- **Cache control** (ESP-IDF `soc/dport_reg.h`): `DPORT_x_CACHE_CTRL` (`0x3FF00040` PRO, `0x3FF00058` APP): bit 3 enable,
  bit 4 flush (completes at once, bit 5 reads back as done). `DPORT_x_CACHE_CTRL1` (`+4`): a set bit blocks a region (0
  IRAM0, 1 IRAM1, 2 IROM0, 3 PSRAM, 4 DROM0); a blocked region or a disabled cache raises the same exceptions as the chip
  (the log says which). After reset the PRO cache is on with all regions open, the APP cache is off.
- **Model of the cache itself** is inferred: one unified instruction + data cache per core, LRU, geometry from the cost table
  (`cache_size`/`cache_ways`/`cache_line`), indexed by virtual address (a flash page mapped twice uses two sets of lines).
  `x32_core` selects whose cache and MMU table an access uses, so an APP-core interpreter only has to set it.
- **PSRAM** (`--psram 4M`, `--psram-mhz`): up to 4 MiB through the same cache at `0x3F800000`, identity-mapped (the normal
  `PSRAM_VADDR_MODE_NORMAL`, no MMU entry). A refill is 79 SPI clocks (QPI command 2, address 6, dummy 5 as in
  `PSRAM_FAST_READ_QUAD_DUMMY`, 32 B at four bits, 2 for `PSRAM_CLK_MODE_DCLK`); a store is written through at 18 clocks
  per word and does not allocate (`psram_wb 1` switches to write-back with write-allocate; a dirty line costs a write
  transfer when it is evicted). Whether the real cache writes through is not confirmed.
- The summary and `--stats-json` split cache hits and misses into instruction fetches and data accesses and count
  evictions and PSRAM refills / stores.

## Profiler

- `--prof FILE`: one row per function, sorted by self cycles: self %, self cycles, inclusive cycles,
  calls, instructions, CPI, and the cycles of each stall cause (interlock, branch, ifetch, dfetch,
  periph, div, exc, rom). Calls and inclusive time come from CALLn/CALLXn/CALL0 and RET/RETW; window
  exceptions show up as `_WindowOverflow8` and so on.
- `--prof-lines FILE`: one row per instruction address with the same split.
- `--prof-folded FILE`: call stacks with self cycles, for `flamegraph.pl` or speedscope.
- **APP CPU:** the profile is kept per core. When the APP CPU ran, its reports are written beside the PRO CPU's with `.app`
  added to each name (`FILE.app` for `--prof`, `--prof-lines` and `--prof-folded`). The PRO CPU's files are unchanged, and a
  single-core run allocates nothing for the APP CPU. The run summary and `--stats-json` are the PRO CPU's; the APP CPU's
  cycles and instructions follow on their own line (`app` in the JSON).
- `--prof-from SYMBOL`: start counting when the PC first reaches SYMBOL on either core (the APP CPU keeps running while it waits), for example `loop`.
- The run summary on stderr gives cycles, instructions, CPI, emulated time, the share of each
  stall cause and the cache hit/miss count; `--stats-json FILE` writes the same as JSON.

Symbols come from the ELF (the image itself, or `--elf FILE` next to a `.bin`).

## HWTEST23: cycle costs on a board

`examples/esp32/hwtest_cycles` times 41 instruction classes with CCOUNT (dependent and independent
ALU, loads, multiply, divide, branches, calls, IRAM and flash code, flash data hits and misses,
GPIO reads and writes, MEMW, DPORT, S32C1I, FPU), first at the bootloader's clock, then at 240 MHz.
It prints `HWT <MHz> <test> <cycles per op x100> <raw cycles>` and runs unchanged in esp32emu.

On a board that already has a bootloader (any board flashed from Arduino or ESP-IDF):

```sh
esptool.py --chip esp32 write_flash 0x10000 examples/esp32/hwtest_cycles/hwtest_cycles.bin
# capture the serial output at 115200 baud into board.log, from "HWT begin" to "HWT end"
build/esp32emu -q --ms 2000 examples/esp32/hwtest_cycles/hwtest_cycles.elf > emu.log
python3 tools/esp32_cycle_compare.py board.log emu.log --model board-model.txt
build/esp32emu --cycle-model board-model.txt ...       # profile with the measured costs
```

The image overwrites the app at 0x10000; flash the normal firmware again afterwards. Rebuild with
`examples/esp32/hwtest_cycles/build.sh` (needs `xtensa-esp32-elf-gcc`). `tests/test_esp32.py`
checks that the compare script recovers the emulator's own defaults from its own output.

## HWTEST24: memory, cache, exceptions and interrupts on a board

HWTEST23 times instruction classes. `examples/esp32/hwtest_system` times what the cost table cannot get
from those: where data lives, how the flash cache is built, and what an exception or interrupt costs.
It measures with CCOUNT only (no logic analyzer), prints ASCII lines at 115200 baud, runs at the
bootloader's clock and then at 240 MHz, and runs unchanged in esp32emu.

| Lines | What | Calibrates |
| --- | --- | --- |
| `HWI` | eFuse words (revision, package, APP CPU disable, MAC), `DPORT_PRO_CACHE_CTRL`/`CTRL1`, SPI0/SPI1 CTRL and CLOCK, VECBASE, PS, PRID | which chip it is, what the cache and flash clock registers say |
| `HWT mem_*` | load, load+use, two loads, store, store+MEMW, store+load, pointer chase for DRAM, SRAM1, IRAM data, RTC fast/slow, ROM data/code, DPORT, UART0, GPIO, TIMG0, RTC_CNTL, eFuse, SPI1, I2S0, flash cache hit | `load_lat`, `iram_load`, `dport_load`, `periph_load_apb`, `periph_store_apb`, `cache_hit` |
| `HWT` special registers | RSR/WSR/XSR, RUR/WUR, RSIL, SSL/SLL, SSAI/SRC, S32C1I | issue cost |
| `HWC stride_*`, `capacity_lines_*`, `assoc_S*_K*` | average cycles per flash read, cold and second pass | `cache_line`, `cache_size`, `cache_ways`, refill cycles (`cache_miss` + SPI read) |
| `HWC exec_512_nops` | 512 NOPs executed from flash, cold and warm | instruction fetch misses |
| `HWT syscall_*`, `winchain_depth_*` | SYSCALL to the vector and round trip; a CALL8 chain 0..24 deep (spills start past 7) | `exc_entry`, `rfe`, window overflow/underflow |
| `HWQ` | CCOMPARE0 (level 1), CCOMPARE1 (level 3), CCOMPARE2 (level 5): CCOUNT at the first vector instruction minus CCOMPARE, 64 samples each while the CPU runs ADD, MULL, QUOU, flash misses, APB reads, DRAM stores, MEMW | interrupt entry, latency behind long instructions and bus waits |
| `HWK` | APP CPU started with a small IRAM loop; this core's DRAM, APB and flash-hit access while it hammers DRAM, APB or DPORT | not modelled (no APP CPU); `absent` in esp32emu |

The image replaces VECBASE with its own table (window handlers copied from the ROM sources, level 1/3/5
handlers that latch CCOUNT) only inside the exception and interrupt tests. Stores in the memory
tests write back the word they read, so no register changes. Nothing writes flash.

**One firmware.** `examples/esp32/hwtest_all` links HWTEST23, 24 and 25 into one image, so a board needs one
flash and one log (rows both would measure appear once). At each clock it runs HWTEST23, then 24, then 25:

```sh
esptool.py --chip esp32 write_flash 0x10000 examples/esp32/hwtest_all/hwtest_all.bin
```

**No bootloader on the board, or you want one file at offset 0?** `examples/esp32/hwtest_all/hwtest_all_flash0x0.bin` is a whole 4 MB-layout flash image (0x72930 bytes):
ESP-IDF v5.3.2 second-stage bootloader (default config, DIO 40 MHz, 4 MB header) at 0x1000, `partitions.csv` (one `factory` app, 1 MB) at 0x8000 and `hwtest_all.bin` at 0x10000. Everything before 0x1000 is 0xFF.
It boots in `esp32emu` (`HWT begin` .. `HWT end`).

```
esptool.py --chip esp32 write_flash 0x0 examples/esp32/hwtest_all/hwtest_all_flash0x0.bin
# capture the serial output at 115200 baud into board.log, from "HWT begin" to "HWT end" (about 15 s)
build/esp32emu -q --ms 12000 examples/esp32/hwtest_all/hwtest_all.elf > emu.log
python3 tools/esp32_cycle_compare.py board.log emu.log --model board-model.txt       # HWTEST23 rows
python3 tools/esp32_hwtest24_report.py board.log emu.log --model board-cache.txt     # HWTEST24/25 rows
build/esp32emu --cycle-model board-model.txt ...        # costs from the board
```

`examples/esp32/hwtest_cycles` and `hwtest_system` still build as separate images for development.

The report names the chip, prints every row next to the cost-table field or device it calibrates and the
emulator's value, and derives cache line size, capacity and associativity from the probes. If the board
resets in the middle of a run, send the last lines; a hang tells which test to drop. `BOARD_ONLY=1 ./build.sh`
adds regions esp32emu does not map (the DPORT AHB alias at 0x600C0000). Rebuild with `build.sh` (needs
`xtensa-esp32-elf-gcc`). **Not run on a board yet**: the register addresses and the cache flush sequence
(`DPORT_PRO_CACHE_CTRL` bit 4 then bit 5, as ESP-IDF's ROM `Cache_Flush` does) come from ESP-IDF headers.

## HWTEST25: peripherals and ROM calls (no wiring)

`examples/esp32/hwtest_system/hwtest_periph.c`, run last in every clock pass of `hwtest_all`. No pin is driven:
SPI3 runs with its chip selects disabled and nothing routed, I2S0 transmits into nothing, TIMG0 timer 0 raises an
interrupt through the interrupt matrix. Every wait has a CCOUNT timeout, so a different peripheral shows up as a
`0`/`timeout` row instead of a hang.

| Lines | What | Calibrates |
| --- | --- | --- |
| `HWS spi3_cpu_<clk>_<bits>b` | cycles from the `SPI_USR` write to `SPI_USR` clear: 80/40/20/10/1 MHz, 1..512 bits, CPU-filled buffer | SPI start latency and per-bit time (the model's "6 APB clocks") |
| `HWS spi3_dma_<clk>_512b` | same, 64 bytes through a DMA descriptor; `spi3_dma_int_raw` is `SPI_DMA_INT_RAW` | DMA start overhead (the model's "+24") |
| `HWB i2s0_raw_*`, `i2s0_fifo_conf_*` | `I2S_INT_RAW` and `FIFO_CONF` after reset, after 16 FIFO writes, at TX start, +2000, +40000, +1000000 cycles and after `INT_CLR` | I2S interrupt bit order, FIFO status |
| `HWR memcpy_*`, `strlen_*`, `xthal_get_ccount`, `ets_printf_chars_*` | ROM function calls: fixed cost, per byte, ROM printf per character into an empty FIFO | `rom_call`, `rom_printf_char` |
| `HWU uart0_64_chars_*` | 64 characters into the UART0 FIFO: fill time, time until the FIFO is empty and until the shifter is idle; `uart0_clkdiv` | UART TX drain at the baud rate |
| `HWG tg0_ticks_per_cycles` | TIMG0 timer 0 ticks (divider 2) per CPU cycles | TIMG0 rate |
| `HWG tg0_alarm_irq_*` | CCOUNT from timer start to the level-3 handler for alarms at 2000 and 20000 ticks, the cycles per tick and the fixed part | alarm to CPU interrupt through the matrix |

The SPI and I2S registers and bit positions come from ESP-IDF `spi_reg.h` / `i2s_reg.h` / `dport_reg.h`
and `spi_ll`; the DMA descriptor layout is `lldesc_t`. esp32emu has no TIMG model and the I2S/SPI models are still the
old stubs on `main`, so those rows read `0` or `timeout` in the emulator until the SPI/I2S/DMA and interrupt-matrix PRs
land; the board values are the point.

**Not in the image** (needs a different setup): PSRAM costs and refill clocks are **unmeasured** (the user's board has no PSRAM; every `psram_*` cost stays inferred). They need the module's PSRAM
initialised with ESP-IDF's driver (WROVER or similar), a separate ESP-IDF-built test that skips cleanly without PSRAM; GPIO output
to input latency, GPIO matrix delays, SPI/I2S pin waveforms, UART/SPI loopback and external-device timing need a wire or a logic analyzer.

## HWTEST27: UART1 DMA, pin patterns and register dumps (`hwtest_wired.c`, hwtest_all v5)

Runs at the end of each clock pass; it needs no wiring for the UART1 DMA rows (UART1 TX goes out on GPIO25 and back into UART1 RX
inside the chip through the GPIO matrix) and uses pins only for a logic analyzer. Rows: `HWD` UART1 + UHCI0 DMA cycles from the
OUT_LINK start write to the first byte, OUT_EOF, TX done and (loopback) IN_SUC_EOF, next to the cycles the wire needs; `HWW` pin
patterns and what the firmware itself measured; `HWX` register dumps (UHCI0, UART1, SPI3) for the SPI/I2S DMA interrupt questions.
Pins: GPIO25 UART1 TX, GPIO26 marker (N pulses of 10 us before test number N, then 100 us quiet; `HWW test_start ... test=N`),
GPIO27 pattern pin, GPIO18 SCK, GPIO23 MOSI, GPIO19 MISO (input, optional jumper to GPIO23), GPIO4 CS. `esp32emu` models the UART1
pad loopback (`esp32_gpio_routes`), the rest of the pins are not routed to anything in the emulator.

## HWTEST28: LEDC, GPIO interrupt, I2C probe, RNG, ROM SPIRead (`hwtest_extra.c`, hwtest_all v6)

Register sequences taken from ESP32fun's classic-ESP32 code (`fun_pwm.h`, `fun_i2c_hw.h`). Needs no wiring: pin levels are read back through the pad
itself (`GPIO_IN` with the input buffer on). Rows `HWP`: `ledc_<hz>hz_dutyNN` (LEDC low-speed channel 0 on GPIO32: period and high time in CPU
cycles against the expected period), `gpio_irq_rising_to_handler_cycles` (GPIO27 rising edge to the level-3 handler through matrix source 22),
`i2c_probe_nack_<hz>` (I2C0 on GPIO21/22 with internal pull-ups, nothing attached: START, address, STOP, NACK time and the command-done time),
`rng_*` (RNG register read cost and how often it changes; esp32emu returns 0, the register is not modelled) and `spiread_<n>` (ROM SPIRead from flash
offset 0x1000, read only). Left out because ESP32fun only supports them on C3/S3: AES, ADC DMA, GDMA, RMT DMA, LCD DMA.

## Findings

- **nosdk32 never sets CPENABLE.** CPENABLE is 0 after reset on Xtensa cores (inferred for the ESP32),
  and the ESP-IDF bootloader is not known to enable the FPU before it jumps to the app. Minespclone's nosdk32 uses floats (first
  in `menuFontDrawTft`) without writing CPENABLE, so on a board it would likely take a
  Coprocessor0Disabled exception into the ROM vector and hang. esp32emu stops there by default;
  `--cpenable` starts with the FPU on. Not yet checked on a board.
- **nosdk32 profile, first 4 s with `--cpenable`** (inferred costs, the divide cost above all):
  `__udivdi3` is 22.6 % of all cycles, called 2.3 million times from `nosdk_cycles64`/`millis`: every `millis()` divides a 64-bit
  cycle count. The menu loop itself (`appLoop`) is 28 %.

## Basic peripherals (`src/components/esp32_*.c`)

The register models live in a library that does not know the CPU: `esp32_periph_read/write(addr, cycle, &cost)` take the CPU cycle
counter and return the stall of the access, `esp32_periph_due/event` run time-driven work, `esp32_irq_pending(core)` gives the
interrupt-matrix output as a 32-bit CPU line mask. `src/esp32/devlib32.c` is the glue: it registers each library window as an `x32_dev_t`, passes accesses with `x32_now`, converts
the library's next event (CPU cycles) to `XE.tick`, keeps `XE.cpu_mhz/apb_mhz` in step with the clock registers, and forwards the
PRO CPU interrupt matrix to `x32_irq_route/x32_irq_set`. Tests: `tests/esp32_periph.c` (library, no CPU) and `tests/esp32_glue.c`
(devices behind `x32_peri_read/write`, events, interrupts, clock).

| Block | Modelled | Not modelled |
| --- | --- | --- |
| Clocks (RTC_CNTL CLK_CONF, DPORT CPU_PER_CONF, SYSCON pre-divider) | XTAL / PLL 80, 160, 240 / RC fast clock (8.5 MHz, `--rc8m-khz`); APB 80 MHz on PLL, APB = CPU below 80 MHz; clocks are exact in kHz and time keeps the fraction (see "Low CPU clocks"); APB and RTC clock domains keep exact counts across changes | APLL, CPU 2x XTAL, RC_FAST calibration, RC divider (CK8M_DIV_SEL) |
| Interrupt matrix (DPORT 0x104/0x218 maps, status words, FROM_CPU 0..3) | 69 sources x 2 cores to 32 lines, level | NMI special handling |
| UART 0..2 | 128-byte FIFOs, CLKDIV with fraction, frame length (data/parity/stop), TX drain time, TX empty/TX done/RX full/RX timeout/overflow interrupts | flow control, RS485, autobaud, break, pins (bytes only) |
| GPIO + IO_MUX | OUT/ENABLE/IN regs and W1TS/W1TC, per-pin interrupts (edge and level, PRO/APP enables), output and input matrix, inversion, constant 0/1 inputs, MCU_SEL must be GPIO to use the matrix | direct IO_MUX peripheral paths, pad pull/drive, sleep hold |
| TIMG0/1 | two 64-bit timers (divider, up/down, load, update, alarm, auto-reload, level interrupt), MWDT with 4 stages (interrupt, CPU/system reset, write protect, feed), RTC calibration | LACT timer, edge interrupts, flash-boot protection |
| RTC_CNTL | TIME_UPDATE counter, main timer alarm, RTC watchdog, reset cause (RESET_STATE), STORE registers kept across system reset, SW reset bits | deep/light sleep, brown-out, power domains |
| eFuse | BLK0..3 read registers, MAC, revision, read/program commands complete at once | burning fuses |
| I2C 0/1 master | command list, 32-byte FIFOs, transaction time from the SCL periods, ACK check, interrupts, attachable device | slave mode, pins, clock stretching |
| LEDC | HS and LS timers, 16 channels, duty latched at the next period, hpoint, waveform seen through the GPIO matrix, overflow interrupt | hardware fade, duty-change interrupt |

Register access cost (`esp32_cost`, in APB clocks, converted to CPU cycles): APB read 7, APB write 4, DPORT read 3 / write 2,
RTC_CNTL read 17 / write 14. `esp32emu` still charges its own `periph_load_apb` / `dport_load` table for every load; the library adds only the
extra RTC_CNTL bridge cost (`extra` of the device read). The library numbers are what the HWTEST23 results should replace. Register offsets and bit positions of every block were compared with ESP-IDF v4.4 `soc/esp32/include/soc/*_reg.h`, `soc.h` and `gpio_sig_map.h`
(three offsets differed and were corrected: LEDC low-speed channels at 0xA0, TIMG interrupt registers at 0x98..0xA4, eFuse command and interrupt
registers at 0x104..0x114; plus the I2C END_DETECT bit, 3). Not in any header and still assumed: the eFuse MAC CRC algorithm (mask ROM
`esp_rom_efuse_mac_address_crc8`), reset values of registers the headers do not give, I2C command op codes (`i2c_struct`), and the access cost numbers.

## Not modelled yet

APP CPU, RMT, Wi-Fi/BT, the PSRAM chip's own commands (only the cache path to it), SRAM0's use as cache memory, the display and OLED models of the ESP8266 emulator (VSPI bytes are counted
but not drawn), the SDL2/web GUI, flash writes persisting to the image file, light/deep sleep, a CPU or system reset requested by a watchdog
(the run stops with a message), UART/I2C pins.
Speed: about 30 to 40 million instructions per second on one host core (6 to 8 times slower than a
240 MHz chip), 20 with the profiler on.

## Extension points for peripheral, DMA and cache code (`src/esp32/dev32.{h,c}`)

- **Layout.** New code goes in `src/esp32/<name>32.c` or `src/components/esp32_<name>.{c,h}`. The Makefile picks up both by wildcard; compile with `-Isrc/esp32`, so `#include "dev32.h"` works.
- **Devices.** Fill an `x32_dev_t` (register window, `reset`, `read`, `write`, `next_event`, `event`) and register it with one line in `x32_dev_init_all()`. Windows are checked before the generic register file in `periph32.c`, so a device replaces only the range it claims. `*extra` is the CPU cycles beyond the cost-table APB/DPORT cost.
- **Time.** Use `XE.tick` (480 ticks per us), `XE.tpc` and `x32_apb_ticks()`. A device reports its next action through `next_event()`. `x32_run` calls `event()` when the tick is reached, and WAITI wakes for it.
- **Interrupts.** Sources use the ETS_*_INTR_SOURCE numbers (0..68). The DPORT `*_INTR_MAP` write handler calls `x32_irq_route(source, line)`. Devices call `x32_irq_set()` (level) or `x32_irq_pulse()` (edge); the result goes to `X.intpend`.
- **DMA.** `x32_dma_read/write` access SRAM and RTC memory without CPU cost. Arbitration stalls are the DMA thread's to model, through `x32_add_cycles` or the `extra` of the CPU access that collides with it.
- **Dual core.** `X`/`XE` hold the running core and `smp32.c` parks the other one. Interrupts are routed per core, see below.

### Interrupt routing per core

The matrix in `dev32.c` keeps one route (DPORT `PRO_*_MAP` or `APP_*_MAP`) and one level per source and core. A level or pulse reaches the INTERRUPT bits of every core whose map routes the source, through `x32_core_intpend()`, so the APP CPU gets peripheral interrupts while it is parked or running. `x32_irq_*_core(core, ...)` sets one core only; the plain `x32_irq_set/pulse/route` keep their old meaning (both cores / PRO map). The peripheral library's sinks now carry the core number.

CPU lines 6, 7, 11, 15, 16 and 29 are the core's own timers, software and profiling interrupts. Mapping a source to one of them disconnects it, so it neither raises nor clears that line. When the APP CPU leaves reset it takes over the sources that are already high.

## SSD1306 OLED on GPIO pins (`src/esp32/oled32.c`)

`--oled-i2c SDA,SCL[,ADDR]` or `--oled-spi MOSI,SCK,DC[,CS]` (with `--oled-size`, `--oled-controller`, `--oled-out FILE.png`) attaches
the ESP8266 emulator's SSD1306/SH1106/SSD1309 panel model (`src/components/ssd1306.c`) to ordinary GPIO pins, for firmware that
bit-bangs the bus (ESP32fun's `i2c_oled` and `spi_oled`). The GPIO out hook feeds the decoder with the levels the chip drives; the
slave ACK pulls SDA low through the external-drive path. `GPIO_PINn_PAD_DRIVER` (open drain) is modelled so a 1 releases the pad,
and external pull-ups are assumed on SDA/SCL. Not modelled: the hardware I2C and SPI peripherals driving the panel, clock stretching.

## UART1 + UHCI0 DMA (`src/components/esp32_uart.c`)

UHCI0 (0x3FF54000) links UART1 to the shared linked-list DMA (`esp32_dma.c`): `DMA_OUT_LINK` (0x24) feeds the TX FIFO from descriptors as
fast as the FIFO has room, `DMA_IN_LINK` (0x28) stores received bytes, and with `CONF0.UART_IDLE_EOF_EN` an idle gap of UART `IDLE_CONF`
(0x40) source clocks after the last byte ends the packet (length written back, owner cleared, EOF, `IN_SUC_EOF`). Register and interrupt
bit numbers are the ones ESP32fun's `fun_uart_udma_esp32.h` uses (ESP-IDF `uhci_reg.h`); everything about timing is inferred, and the
classic-chip erratum of needing four spare bytes in the last RX descriptor is not modelled. UART baud generation now honours
`CONF0.TICK_REF_ALWAYS_ON` (bit 27): cleared, the divider counts the 1 MHz REF_TICK, which ESP32fun uses for UART1.
`--uart1-in TEXT [--uart1-in-ms N]` puts bytes on UART1's RX pin and `--uart1-out FILE` records what UART1 sends.

## ROM direct boot (app at flash 0x1000)

A whole-flash image with an app (0xE9) at 0x1000 and no partition table at 0x8000 is what `esptool write_flash 0x0` of an
ESP32fun image looks like: the ROM loads it itself, with no second-stage bootloader. esp32emu then prints the ROM boot text
(copied from a real board's log; `ho 0 tail 12 room 4` after a segment whose length is 12 mod 16 is inferred from two logs),
leaves CPU and APB on the 40 MHz crystal with the clock registers at reset values, and programs UART0 for 115200 baud from the
crystal like the ROM does. Against the board log of `examples/esp32/esp32fun/hello_flash0x0.bin`: first `hello` at CCOUNT 680347
(board 684962), 40117792 / 40031778 cycles between hellos (board 40122941 / 40038299): about 6.5 k cycles (0.016 %) short per
one-second loop, not yet explained.

## Low CPU clocks (HWTEST26)

What a classic ESP32 offers below 80 MHz, from ESP-IDF v4.4 `rtc_clk.c` (Arduino's `setCpuFrequencyMhz()` ends in the same registers):

- **Crystal divided** (`SOC_CLK_SEL` 0, `SYSCON_SYSCLK_CONF.PRE_DIV_CNT + 1`): 40, 20, 10 MHz on a 40 MHz crystal (Arduino offers XTAL, XTAL/2, XTAL/4), and any other `40 / n`
  (8, 5, 4, 2, 1 MHz) by writing the register. APB equals the CPU clock. `rtc_clk_cpu_freq_to_xtal()` also calls `ets_update_cpu_frequency()`, writes
  `SYSCON_XTAL_TICK_CONF = MHz - 1` and the APB value into `RTC_CNTL_STORE5`.
- **RC fast clock** (`SOC_CLK_SEL` 2, `rtc_clk_cpu_freq_to_8m()`): IDF assumes 8.5 MHz (`RTC_FAST_CLK_FREQ_8M`, +-5% between chips) and passes 8 to
  `ets_update_cpu_frequency()`. CPU and APB both run from it. Arduino has no menu entry for it.

esp32emu: the library reports exact clocks, `XE.cpu_khz/apb_khz`; the tick (1/480 us) is no longer a whole number per CPU cycle at 8.5 MHz (56.47), so
`x32_ticks_of()` carries the fraction. The RC clock defaults to 8.5 MHz, `--rc8m-khz N` sets another. The flash SPI clock is APB divided by the divider
the bootloader or ROM programmed, so esp32emu lets it follow APB (`x32_flash_khz()`: the header clock times APB / the APB at boot); a refill therefore costs the
same number of CPU cycles at 80, 40 or 10 MHz. `--flash-fixed` keeps the header clock instead. **Both are inferred until the board runs HWTEST26.** The cost tables
(80 MHz set below 160 MHz) are also only measured at 80 and 240 MHz.

HWTEST26 is the last phase of `hwtest_all` (`examples/esp32/hwtest_system/hwtest_clocks.c`, `hwt26_clocks()`). For the crystal (40) and /2, /4, /5, then the RC clock
(label 9 in the `HWT` lines so it does not collide with XTAL/5 = 8) it switches the clock, moves the console divider (APB / 115200), then prints:

| Line | What |
| --- | --- |
| `HWL 40 slow_clk_hz` | the RTC slow clock (150 kHz RC), calibrated against the crystal with TIMG0 (`TIMG_RTCCALICFG`); it is the stopwatch for the rest |
| `HWL <c> clk_cpu_apb_khz_x10` | CPU and APB clock in 0.1 kHz, measured with CCOUNT and TIMG0 timer 0 over 4000 RTC ticks. For label 9 this is the real RC frequency of the chip: give it to `--rc8m-khz` (divide by 10) |
| `HWL <c> delay_1000us_cycles` | cycles of ROM `ets_delay_us(1000)` with the ROM's ticks-per-us still at 40, then after `ets_update_cpu_frequency_rom()` |
| `HWL <c> switch_cycles` | cycles of the register sequence itself |
| `HWL <c> uart0_clkdiv` | divider register written for 115200 baud (RC clock: from the measured frequency, so the log stays readable) |
| `HWT <c> ...` | every hwtest_cycles row again at that clock: taken branch, loads, GPIO/DPORT reads, flash refill (`drom_stride`, `flash_add`) |

Read the board log with `tools/esp32_cycle_compare.py` (rows `HWT 20`, `HWT 10`, `HWT 8`, `HWT 9` next to esp32emu). After the last clock it returns to the crystal and
240 MHz. The whole image takes a little longer than the 15 s of the earlier versions.
