# AGENTS.md — ESP8266/ESP32 Emulator GUI

Read **`docs/MAP.md` first** to locate the exact file/symbol, then open only the line range you need. Do **not** read whole large files (`src/gui_sdl.c`, `gui/index.html`, `gui/flasher.html`) unless required. Regenerate `docs/MAP.md` with `python3 tools/gen_code_map.py` after adding/moving files.

## Rules & Invariants

1. **Peripherals live in `src/components/<name>.{h,c}`** — static state, `*_reset()`, `*_read()`/`*_write()`, optional `*_due()`/`*_event()`. Register in `COMPONENTS_SRC` (`Makefile`), hook in `src/soc.c`, add a test in `tests/`. Keep `src/soc.c` thin (dispatch/schedule/reset only).
2. **Timebase**: `E.tick` = 160 MHz (`160 ticks = 1 µs`). LA divider quantizes to `2 * div` ticks (`80 MHz / div`). UART bit time = `2 * CLKDIV`.
3. **SPI TFT (`src/components/tft_spi.{h,c}` & `gui/esp32_worker.js`)**:
   - Controllers: `ST7735`, `ST7789` (IPS: `INVON 0x21` = normal), `ILI9341` (BGR), `ILI9488` (BGR + default 18-bit RGB666 `0x06`), `GC9A01` (240×240 round IPS BGR), `ST7796` (320×480 BGR). Max `480×480`. OLED (`src/components/ssd1306.c`): `SSD1306`, `SH1106` (132-col RAM, 2 px offset), `SSD1309`.
   - Full GRAM per controller (`tft_spi_native_gram`): `MV` exchanges the counter's column/row, then `MX`/`MY` mirror across the whole frame memory (ST7789VI 8.12). Window: `--tft-offset X,Y` = fixed glass position (hardware); without it the window follows MX/MY/MV (old picture; keep Minespclone captures byte-identical). `BGR` (`0x08`) applies at write, `panel_bgr`, idle, INVON at display time. Power-on GRAM noise = `tft_spi_power_on_pixel(seed, col, row)` (random with `--tft-offset`, else zero), refilled only by `soc_power_on`. Keep `gui/esp32_worker.js` `st` in step (`tests/tft_web.mjs`).
   - Keep `gui/index.html` `#stRes` / `#stVariant` filtered per controller.
4. **RTC / deep sleep (`src/components/rtc.c`)**: Window `0x60000700..7FF` survives `soc_reset(true)`; only `soc_power_on()` clears it. Deep sleep requires `0x708` bit 20 **and** `0x744` bit 5 (`system_deep_sleep_instant`).
5. **icache (`src/components/icache.c`)**: Refills must clear `IC.last_line`. Tests mutating `E.flash` need a flush or `IC.model = 0`.
6. **Zero external deps in `gui/`**: Keep `gui/server.py` (stdlib) and `gui/index.html` / `gui/flasher.html` zero-build. `src/main.c` emits `disp` (50 ms), `buzz` (25 ms), and `la` (100 ms) JSON only when `!quiet && !gui_enable`.
7. **SDL2 GUI limits (`src/gui_sdl.c`)**: `g_dbg_sub_btns[16]`, 9 tabs (`g_dbg_tab_rects[9]`), `g_bp_hex[64]`, VCD-safe LA labels (`[A-Za-z0-9_.-/]`).
8. **Hardware reference**: [pvvx/esp8266web](https://github.com/pvvx/esp8266web). Cite it when behavior is inferred.
9. **CLI & telemetry sync (`src/main.c`)**: Document every new CLI flag in `usage_exit()` (`-h`/`--help`), keep `--tft-controller` synced with `TFT_CTRL_*`, and gate optional stdout telemetry behind `watch_*` (which default `false` in `--gui` mode).

10. **Clock tree (`src/components/clock.c`)**: CPU and APB are separate (`E.cpu_khz`, `E.apb_khz`; ticks are 160 MHz, fractional via `E.tpc_fp`). PLL I2C writes (block 0x67 regs 1/2, via ROM i2c entries) and DPORT 0x14 bit 0 (CPU x2) change them. Table verified on hardware for 52/80/115/160/173/231/320 (hwtest14); 0xC8/0x11 and 0xC8/0xA1 pairs are inferred. Reset clock is 52 MHz (hardware); `--reset-clock 80` is only for images that expect the clock already set. SDK images program the PLL themselves. Peripherals must use `apb_to_ticks`/`cyc_to_ticks`, not `E.tpc`. FRC1/FRC2 interrupts are gated by DPORT `0x3FF00004` bits 1/2 (measured). Hardware-validation history, findings and open items: `docs/HARDWARE-VALIDATION.md`.

11. **Classic ESP32 runner (`src/esp32/`, `build/esp32emu`, docs `docs/ESP32.md`)**: separate from the ESP8266 code (own state `X`/`XE`, no shared globals). Every timing number lives in `struct x32_costs` (`src/esp32/esp32.h`) and is inferred until HWTEST23 (`examples/esp32/hwtest_cycles`) runs on a board; HWTEST24 (`examples/esp32/hwtest_system`, report `tools/esp32_hwtest24_report.py`) covers memory regions, the flash cache, exceptions and interrupts, HWTEST25 (`hwtest_periph.c`) SPI/I2S/UART/TIMG/ROM calls; the one image to flash is `examples/esp32/hwtest_all`; keep `tools/esp32_cycle_compare.py derive()` in step when a cost or a bench changes (`tests/test_esp32.py` checks the round trip). ROM functions are C at their ROM addresses in `src/esp32/rom32.c` (addresses from ESP-IDF `esp32.rom.ld`); window vectors are real code from `src/esp32/rom/vectors.S`, regenerated with `tools/esp32_rom_vectors.sh`. Prebuilt `examples/esp32/*/*.elf|.bin` are committed (CI has no Xtensa toolchain); rebuild them with their `build.sh` when the sources change.

## Verify Before Finishing

```bash
make -j4 && make check                    # native CLI + C/Python tests (0 warnings), includes build/esp32emu
make gui -j4                              # requires libsdl2-dev
make wasm                                 # requires emsdk (CI runs this on push)
python3 -m py_compile gui/server.py       # web server syntax
node --input-type=module --check < gui/esp32_worker.js
```

More detail (only read when needed): `docs/ARCHITECTURE.md`, `docs/TESTING.md`, `docs/NETWORKING.md`, `docs/USER-MANUAL.md`, `docs/BENCHMARKS.md`, `docs/HARDWARE-VALIDATION.md` (real-chip captures vs emulator, open items).
