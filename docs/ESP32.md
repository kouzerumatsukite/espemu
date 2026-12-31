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

## What runs

- **Images:** a whole flash image (bootloader at 0x1000, partition table at 0x8000), an app image
  (`0xE9...`, placed at 0x10000) or an ELF. The loader does what the ESP-IDF second-stage
  bootloader does for the app: copies the RAM segments, maps the DROM/IROM segments through the
  flash MMU, turns the cache on and enters the app at 80 MHz as if called with CALLX8. The
  bootloader itself is not run.
- **Bare-metal firmware** that uses the ROM functions in `src/esp32/rom32.c` (ets_printf,
  ets_delay_us, ets_update_cpu_frequency_rom, SPIRead/SPIWrite/SPIEraseSector, rom_i2c_writeReg,
  uart_tx_one_char, memcpy/memset, ...). A call to any other ROM address stops the run with its
  address. ESP-IDF / Arduino-ESP32 apps need FreeRTOS, interrupts and many more ROM functions and do
  not run yet.
- **Minespclone `nosdk32`** (V64fn) boots: clock switch to 240 MHz, LittleFS mount, TFT init over
  VSPI, then the TFT menu loop. Its first float instruction stops the run with
  Coprocessor0Disabled unless `--cpenable` is given (see Findings).

## CPU model

ISA options of the ESP32 core: code density, zero-overhead loops, extended L32R, MUL16, MUL32
(+ MULUH/MULSH), DIV32, NSA/MIN/MAX/SEXT/CLAMPS, booleans, single-precision FPU, 64 windowed AR
registers with window overflow/underflow exceptions (handlers run as real code in the emulated ROM,
`src/esp32/rom/vectors.S`), MOVSP, S32C1I, thread pointer, 32 interrupts at levels 1..5, debug (6),
NMI (7), three CCOMPARE timers. Not modelled: MAC16, the APP CPU, the interrupt matrix, TLB/MPU.

DIV0.S, NEXP01.S, MADDN.S, DIVN.S and the other division/square-root helper instructions run with
the timing of the real sequence, but their exact bit results are not public: the final DIVN.S of a
`__divsf3` / `__ieee754_sqrtf` sequence returns the IEEE quotient / root of the operands that
MKDADJ.S / MKSADJ.S saw. The intermediate registers hold close approximations.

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
| `cache_hit`, `cache_miss` | 0, 8 | extra cycles of a hit; fixed cycles of a refill on top of the SPI read |
| `rom_call`, `rom_printf_char` | 20, 30 | C-implemented ROM functions |

A register read waits until the register is ready (a scoreboard over the 64 physical AR, 16 FR and
the booleans), so dependent chains cost more than independent ones. A cache refill reads one line
over SPI at the image header's mode and clock: command, address and mode bits, dummy clocks, data,
for example 152 flash clocks for DIO at 40 MHz (912 CPU cycles at 240 MHz) and 84 for QIO.
`--flash-mode` / `--flash-mhz` override the header. UART0 TX drains at the baud rate set in CLKDIV,
SPI2/SPI3 transfers keep `SPI_USR` set for their bit time.

**Every default is inferred** from the LX6 pipeline (I R E M W) and has not been compared with a
board yet. HWTEST23 below measures each of them.

## Profiler

- `--prof FILE`: one row per function, sorted by self cycles: self %, self cycles, inclusive cycles,
  calls, instructions, CPI, and the cycles of each stall cause (interlock, branch, ifetch, dfetch,
  periph, div, exc, rom). Calls and inclusive time come from CALLn/CALLXn/CALL0 and RET/RETW; window
  exceptions show up as `_WindowOverflow8` and so on.
- `--prof-lines FILE`: one row per instruction address with the same split.
- `--prof-folded FILE`: call stacks with self cycles, for `flamegraph.pl` or speedscope.
- `--prof-from SYMBOL`: start counting when the PC first reaches SYMBOL, for example `loop`.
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

```sh
esptool.py --chip esp32 write_flash 0x10000 examples/esp32/hwtest_system/hwtest_system.bin
# capture the serial output at 115200 baud into board.log, from "HWT begin" to "HWT end" (about 10 s)
build/esp32emu -q --ms 6000 examples/esp32/hwtest_system/hwtest_system.elf > emu.log
python3 tools/esp32_hwtest24_report.py board.log emu.log --model board-cache.txt
build/esp32emu --cycle-model board-cache.txt ...        # cache_line / cache_size / cache_ways from the board
```

The report names the chip, prints every row next to the cost-table field or device it calibrates and the
emulator's value, and derives cache line size, capacity and associativity from the probes. If the board
resets in the middle of a run, send the last lines; a hang tells which test to drop. `BOARD_ONLY=1 ./build.sh`
adds regions esp32emu does not map (the DPORT AHB alias at 0x600C0000). Rebuild with `build.sh` (needs
`xtensa-esp32-elf-gcc`). **Not run on a board yet**: the register addresses and the cache flush sequence
(`DPORT_PRO_CACHE_CTRL` bit 4 then bit 5, as ESP-IDF's ROM `Cache_Flush` does) come from ESP-IDF headers.

## Findings

- **nosdk32 never sets CPENABLE.** CPENABLE is 0 after reset on Xtensa cores (inferred for the ESP32),
  and the ESP-IDF bootloader is not known to enable the FPU before it jumps to the app. Minespclone's nosdk32 uses floats (first
  in `menuFontDrawTft`) without writing CPENABLE, so on a board it would likely take a
  Coprocessor0Disabled exception into the ROM vector and hang. esp32emu stops there by default;
  `--cpenable` starts with the FPU on. Not yet checked on a board.
- **nosdk32 profile, first 4 s with `--cpenable`** (inferred costs, the divide cost above all):
  `__udivdi3` is 22.6 % of all cycles, called 2.3 million times from `nosdk_cycles64`/`millis`: every `millis()` divides a 64-bit
  cycle count. The menu loop itself (`appLoop`) is 28 %.

## Not modelled yet

APP CPU, the interrupt matrix and peripheral interrupts, timers (TIMG), RMT, I2C controllers,
LEDC, Wi-Fi/BT, PSRAM, the display and OLED models of the ESP8266 emulator (VSPI bytes are counted
but not drawn), the SDL2/web GUI, flash writes persisting to the image file, light/deep sleep.
Speed: about 30 to 40 million instructions per second on one host core (6 to 8 times slower than a
240 MHz chip), 20 with the profiler on.
