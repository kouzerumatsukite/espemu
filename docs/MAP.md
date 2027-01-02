# Code Map (`docs/MAP.md`)

Generated 2027-01-02 13:13 UTC by `tools/gen_code_map.py` (fingerprint `5f4f429b8713`). Read this first, then open only the target file or line range.

## Architecture (1 paragraph)

`src/cpu.c` (Xtensa LX106) and `src/rom.c` drive `src/soc.c` (memory map, MMIO dispatch, event scheduler, reset). Every peripheral lives in `src/components/*.c` with static state and `*_reset/*_read/*_write/*_due/*_event` hooks. `src/main.c` wraps it with CLI flags, JSON events, and either the native SDL2 GUI (`src/gui_sdl.c`) or stdin/stdout bridged by `gui/server.py` (local) / `gui/wasm_worker.js` (WASM). In the browser (`gui/index.html`), switching to ESP32/S3/C3/C6/P4 routes to `gui/esp32_worker.js` (Espressif `esp-emu` WASM co-sim with JS-emulated SSD1306 + SPI TFT and 10 virtual modules).

## Where to look

| Topic | File / Symbol |
| --- | --- |
| Classic ESP32 runner (LX6, cycle model, profiler) | src/esp32/*.c, docs/ESP32.md, examples/esp32/, tests/test_esp32.py |
| Memory map, MMIO dispatch, event order | src/soc.c (peri_read/peri_write/soc_events), src/soc_internal.h |
| Add a new peripheral | src/components/<name>.{h,c} → add to COMPONENTS_SRC in Makefile → hook in src/soc.c → test in tests/ |
| SPI TFT (ST7735/ST7789/ILI9341/ILI9488/GC9A01/ST7796) | src/components/tft_spi.{h,c}, gui/esp32_worker.js (st), gui/wasm_worker.js (case 'st7735'), tests/tft_spi.c, tests/tft_web.mjs |
| SSD1306 OLED (I2C/SPI/mixing) | src/components/ssd1306.{h,c}, gui/esp32_worker.js (ssd) |
| HSPI / SPI_FWRITE_DUAL / MISO slave | src/components/hspi.{h,c} |
| Web UI TFT/OLED controls & dropdowns | gui/index.html (#dispcard, TFT_VARIANTS, TFT_CTRL_RES, filterTftDropdowns) |
| ESP32 co-sim & virtual modules | gui/esp32_worker.js, scripts/fetch_esp_emu.sh |
| Native ESP32 profiling & I2S captures | scripts/profile_esp32.py, tests/test_profile_esp32.py |
| Web UI ↔ native CLI protocol | src/main.c (handle_command, emit_*) ↔ gui/server.py ↔ gui/index.html |
| CLI flags (--tft-controller, --tft-offset/-gram/-flip/-bl, --st7735-*) | src/main.c |
| SDL2 debugger / 9-tab panel | src/gui_sdl.c |
| RTC / deep sleep / wake | src/components/rtc.{h,c}, src/main.c (deep_sleep) |
| Flash cache / SPI0 flash chip | src/components/icache.{h,c}, src/components/spi0_flash.{h,c}, src/components/spi_flash_chip.{h,c} |
| UART timing / FIFOs / loopback | src/components/uart.{h,c} |
| I2S / SLC DMA | src/components/i2s_slc.{h,c} |
| Logic Analyzer & Signals view | src/components/logic_analyzer.{h,c}, gui/index.html |
| ROM HLE / exception vectors | src/rom.c |
| Web Serial flasher | gui/flasher.html |
| Flasher xz mode (encoder, ESP8266 stub, tests) | gui/lzma_enc.js, gui/xz_stub.js, tools/xzstub/, tests/flasher_xz.mjs |

## Files

| File | Lines | KB | Purpose |
| --- | ---: | ---: | --- |
| `.github/workflows/wasm-pages.yml` | 79 | 2.2 | CI builds, smoke-tests, and deploys build/site (including pinned esp-emu). |
| `Makefile` | 264 | 15.8 | Native (make, make gui, make network), check, and WASM (make wasm) build. |
| `examples/esp32/hwtest_cycles/bench.S` | 97 | 4.1 | HWTEST23 benchmark loops (one instruction class per function). |
| `examples/esp32/hwtest_cycles/build.sh` | 7 | 0.4 | Test / example / support file. |
| `examples/esp32/hwtest_cycles/hwtest_cycles.c` | 118 | 5.6 | HWTEST23: CCOUNT cycles per instruction class on a real ESP32 and in esp32emu. |
| `examples/esp32/selftest/asm.S` | 59 | 1.2 | Test / example / support file. |
| `examples/esp32/selftest/build.sh` | 7 | 0.4 | Test / example / support file. |
| `examples/esp32/selftest/selftest.c` | 79 | 3.8 | ESP32 instruction-result checks (windows, loops, div, FPU div/sqrt, S32C1I, ROM helpers). |
| `examples/tft_scroller/TFT_eSPI.h` | 69 | 3.0 | Test / example / support file. |
| `examples/tft_scroller/build.sh` | 19 | 1.4 | Test / example / support file. |
| `examples/tft_scroller/main_scroller.cpp` | 9 | 0.3 | Test / example / support file. |
| `gui/analyzer.html` | 1724 | 87.1 | Test / example / support file. |
| `gui/esp32_worker.js` | 996 | 34.1 | ESM worker bridging Espressif esp-emu WASM co-sim (SSD1306/TFT/modules). |
| `gui/flasher.html` | 2190 | 102.9 | Web Serial ROM-SLIP flasher (synced from Minespclone). |
| `gui/index.html` | 6216 | 312.7 | Zero-build SPA web UI (ESP8266/ESP32 switch, TFT/OLED, Signals/LA, console). |
| `gui/lzma_enc.js` | 222 | 9.8 | LZMA1 encoder for the web flasher's xz mode (hash chains + rep matches, window 32 KiB). |
| `gui/relocate.js` | 393 | 24.6 | Moves bad-sector data to free sectors and re-points 0x402xxxxx pointers (flasher option, tools/relocate.mjs). |
| `gui/server.py` | 1630 | 74.3 | Zero-dep Python stdlib HTTP/SSE server for native CLI. |
| `gui/shift_trace.js` | 34 | 1.9 | Test / example / support file. |
| `gui/vkz_api.js` | 61 | 3.7 | Test / example / support file. |
| `gui/wasm_jit.js` | 1373 | 61.6 | Test / example / support file. |
| `gui/wasm_worker.js` | 552 | 18.2 | Web worker for native ESP8266 WASM build. |
| `gui/xz_stub.js` | 7 | 6.2 | Generated: base64 of the ESP8266 xz flasher stub (tools/xzstub/embed.py). |
| `scripts/build_reference.py` | 314 | 13.7 | Test / example / support file. |
| `scripts/elfsyms.py` | 36 | 1.5 | Test / example / support file. |
| `scripts/evidence.py` | 140 | 6.2 | Test / example / support file. |
| `scripts/fetch_esp_emu.sh` | 22 | 0.7 | Fetches esp-emu WASM runtime & virtual modules into build/site/esp32. |
| `scripts/line_profile_src.py` | 105 | 4.4 | Test / example / support file. |
| `scripts/mask.py` | 151 | 7.0 | Test / example / support file. |
| `scripts/network_check.py` | 679 | 31.2 | Test / example / support file. |
| `scripts/network_profile.py` | 259 | 12.2 | Test / example / support file. |
| `scripts/ota_rehearsal.py` | 189 | 9.6 | Test / example / support file. |
| `scripts/prof.py` | 18 | 0.7 | Test / example / support file. |
| `scripts/profile_esp32.py` | 113 | 5.2 | Native Espressif ESP32 backend profiling, parallel image runs, I2S WAV and trace. |
| `scripts/profiles.py` | 75 | 3.3 | Test / example / support file. |
| `scripts/regression.py` | 216 | 9.8 | Test / example / support file. |
| `scripts/romcalls.py` | 46 | 1.8 | Test / example / support file. |
| `scripts/support.py` | 34 | 1.2 | Test / example / support file. |
| `scripts/watchdog_check.py` | 57 | 2.9 | Test / example / support file. |
| `src/chip_profile.c` | 74 | 2.5 | Chip variant definitions & defaults. |
| `src/chip_profile.h` | 44 | 1.4 | Chip profile struct/API. |
| `src/components/buzzer.c` | 179 | 6.0 | 4-slot buzzer mixer. |
| `src/components/buzzer.h` | 5 | 0.1 | Buzzer hooks. |
| `src/components/clock.c` | 52 | 1.8 | Test / example / support file. |
| `src/components/clock.h` | 10 | 0.8 | Test / example / support file. |
| `src/components/dport_mac.c` | 143 | 5.5 | DPORT, eFuse, WDEV, MAC TX completion. |
| `src/components/dport_mac.h` | 9 | 0.3 | DPORT/MAC hooks. |
| `src/components/esp32_dma.c` | 82 | 2.4 | Test / example / support file. |
| `src/components/esp32_dma.h` | 30 | 1.4 | Test / example / support file. |
| `src/components/esp32_dport.c` | 79 | 3.6 | Test / example / support file. |
| `src/components/esp32_efuse.c` | 65 | 2.7 | Test / example / support file. |
| `src/components/esp32_gpio.c` | 230 | 9.3 | Test / example / support file. |
| `src/components/esp32_i2c.c` | 139 | 5.9 | Test / example / support file. |
| `src/components/esp32_i2s.c` | 253 | 11.0 | Test / example / support file. |
| `src/components/esp32_i2s.h` | 52 | 2.7 | Test / example / support file. |
| `src/components/esp32_ledc.c` | 149 | 6.7 | Test / example / support file. |
| `src/components/esp32_periph.c` | 185 | 7.7 | Test / example / support file. |
| `src/components/esp32_periph.h` | 112 | 7.4 | Test / example / support file. |
| `src/components/esp32_periph_internal.h` | 79 | 3.6 | Test / example / support file. |
| `src/components/esp32_rtc.c` | 186 | 8.0 | Test / example / support file. |
| `src/components/esp32_spi.c` | 296 | 12.2 | Test / example / support file. |
| `src/components/esp32_spi.h` | 48 | 2.8 | Test / example / support file. |
| `src/components/esp32_timg.c` | 203 | 8.3 | Test / example / support file. |
| `src/components/esp32_uart.c` | 330 | 13.6 | Test / example / support file. |
| `src/components/gpio.c` | 258 | 10.2 | GPIO, GPIO16, IO_MUX, sigma-delta, pin levels, soc_set_input. |
| `src/components/gpio.h` | 23 | 1.2 | GPIO component hooks. |
| `src/components/gpio_expander.c` | 342 | 10.8 | Test / example / support file. |
| `src/components/gpio_expander.h` | 49 | 1.9 | Test / example / support file. |
| `src/components/gpio_export.c` | 595 | 21.9 | Test / example / support file. |
| `src/components/gpio_export.h` | 53 | 2.8 | Test / example / support file. |
| `src/components/hspi.c` | 360 | 17.5 | SPI1 master (MOSI/MISO, DOUTDIN, dual/quad, SPI_FWRITE_DUAL, clock timing). |
| `src/components/hspi.h` | 17 | 1.0 | HSPI component hooks. |
| `src/components/i2s_slc.c` | 494 | 17.6 | I2S + SLC DMA (128-word FIFOs, descriptor chains, INUM_SLC). |
| `src/components/i2s_slc.h` | 35 | 1.8 | I2S/SLC hooks. |
| `src/components/icache.c` | 130 | 5.6 | Flash instruction cache (DPORT 0x0C/0x24, miss ticks). |
| `src/components/icache.h` | 6 | 0.2 | icache hooks. |
| `src/components/icache_prof.c` | 469 | 13.7 | Test / example / support file. |
| `src/components/icache_prof.h` | 98 | 2.8 | Test / example / support file. |
| `src/components/line_prof.c` | 177 | 7.2 | Test / example / support file. |
| `src/components/line_prof.h` | 59 | 2.9 | Test / example / support file. |
| `src/components/logic_analyzer.c` | 333 | 11.9 | Logic analyzer ring buffer, divider, trigger, duration cap. |
| `src/components/logic_analyzer.h` | 5 | 0.2 | Logic analyzer hooks. |
| `src/components/png_writer.c` | 108 | 3.5 | Zero-dep PNG writer for TFT/OLED snapshots. |
| `src/components/rtc.c` | 88 | 3.9 | RTC timer (absolute E.tick), deep sleep (0x708/0x744), wake. |
| `src/components/rtc.h` | 13 | 0.6 | RTC component hooks. |
| `src/components/spi0_flash.c` | 380 | 18.0 | SPI0 flash controller & spi_flash_* helpers. |
| `src/components/spi0_flash.h` | 19 | 1.2 | SPI0 flash controller API. |
| `src/components/spi_flash_chip.c` | 251 | 10.6 | SPI flash chip model (commands, status/QE/WEL, USR path). |
| `src/components/spi_flash_chip.h` | 33 | 1.8 | SPI flash chip API. |
| `src/components/ssd1306.c` | 637 | 24.1 | I2C/SPI/bit-bang SSD1306 OLED with 1/2/3/4-bit mixing. |
| `src/components/ssd1306.h` | 10 | 0.4 | SSD1306 component hooks. |
| `src/components/tft_spi.c` | 591 | 22.2 | MIPI DBI SPI TFT (ST7735/ST7789/ILI9341/ILI9488/GC9A01/ST7796): full GRAM, MADCTL MV/MX/MY, glass window, scroll/partial/idle/sleep, 12/16/18-bit, flip, backlight. |
| `src/components/tft_spi.h` | 45 | 1.6 | SPI TFT constants (TFT_MAX_W/H, TFT_CTRL_*, TFT_FLIP_*), bus hooks & GRAM helpers. |
| `src/components/timers.c` | 137 | 4.6 | FRC1/FRC2 hardware timers. |
| `src/components/timers.h` | 10 | 0.4 | Timer component hooks. |
| `src/components/uart.c` | 323 | 14.2 | UART0/1 timing, 128B FIFOs, loopback, errors, break, autobaud. |
| `src/components/uart.h` | 10 | 0.5 | UART component hooks. |
| `src/components/usb_ls.c` | 279 | 13.2 | Test / example / support file. |
| `src/components/usb_ls.h` | 16 | 1.0 | Test / example / support file. |
| `src/components/vkz.c` | 601 | 26.3 | Test / example / support file. |
| `src/components/vkz.h` | 34 | 2.6 | Test / example / support file. |
| `src/components/vkz_vcd.c` | 321 | 15.3 | Test / example / support file. |
| `src/components/vkz_vcd.h` | 20 | 1.2 | Test / example / support file. |
| `src/components/wasm_jit_bridge.c` | 169 | 6.3 | Test / example / support file. |
| `src/components/wasm_jit_bridge.h` | 53 | 1.6 | Test / example / support file. |
| `src/components/watchdog.c` | 89 | 2.4 | Hardware WDT. |
| `src/components/watchdog.h` | 13 | 0.4 | Watchdog hooks. |
| `src/cpu.c` | 1104 | 47.9 | Xtensa LX106 interpreter, disassembler, breakpoints, PC profiler. |
| `src/crypto.c` | 195 | 8.6 | Minimal crypto stubs for SDK Wi-Fi/TLS. |
| `src/crypto.h` | 15 | 1.0 | Test / example / support file. |
| `src/emu.h` | 512 | 26.2 | Public structs & C API (CPU, SoC, displays, buzzers, LA, console, debugger). |
| `src/esp32/boot32.c` | 251 | 11.3 | ESP32 image loading (flash image + partition table, app image, ELF) and ELF symbols. |
| `src/esp32/cache32.c` | 247 | 9.8 | Test / example / support file. |
| `src/esp32/cpu32.c` | 1008 | 53.7 | Xtensa LX6 interpreter (windows, loops, FPU, booleans) with the scoreboard cycle model; exceptions, interrupts, CCOMPARE. |
| `src/esp32/dev32.c` | 147 | 4.5 | Test / example / support file. |
| `src/esp32/dev32.h` | 49 | 3.6 | Test / example / support file. |
| `src/esp32/devlib32.c` | 146 | 6.0 | Test / example / support file. |
| `src/esp32/display32.c` | 58 | 2.6 | Test / example / support file. |
| `src/esp32/esp32.h` | 286 | 18.1 | Classic ESP32 (LX6) runner: memory map, CPU state, cycle cost table (x32_costs), API of the esp32 files. |
| `src/esp32/main32.c` | 289 | 18.5 | esp32emu CLI: run limits, --cycle-model, --prof*, run summary. |
| `src/esp32/mem32.c` | 187 | 8.8 | ESP32 memory map, flash MMU, PRO CPU flash cache model and refill timing, peripheral bus waits. |
| `src/esp32/oled32.c` | 84 | 3.4 | Test / example / support file. |
| `src/esp32/periph32.c` | 45 | 1.3 | ESP32 UART0 (FIFO timing), clock registers, MMU table, GPIO out, SPI2/SPI3 busy time. |
| `src/esp32/prof32.c` | 280 | 10.8 | ESP32 cycle profiler: per address by cost category, call tree (self/inclusive), folded stacks. |
| `src/esp32/rom32.c` | 284 | 12.9 | ESP32 mask ROM: window vectors (rom/vectors.S) and C versions of ets_printf, SPIRead, ets_delay_us, ... |
| `src/esp32/smp32.c` | 161 | 6.0 | Test / example / support file. |
| `src/esp32/x32_internal.h` | 12 | 0.7 | Glue between the ESP32 runner files (issue cycle, fault longjmp, log). |
| `src/gui_sdl.c` | 4021 | 194.7 | Native SDL2 GUI, audio mixer, 9-tab debugger, serial KB/mouse capture. |
| `src/host_dns.c` | 313 | 10.7 | Local DNS responder for virtual network. |
| `src/host_dns.h` | 19 | 0.9 | Local DNS API. |
| `src/host_net.c` | 245 | 8.1 | libslirp host networking backend. |
| `src/host_net.h` | 10 | 0.4 | Host networking API. |
| `src/main.c` | 3259 | 143.2 | CLI runner, stdin cmd loop, JSON events (disp/buzz/la/pins), SDL2 host loop. |
| `src/net.c` | 355 | 15.3 | Virtual Wi-Fi/net stack glue. |
| `src/net.h` | 48 | 1.9 | Virtual net stack API. |
| `src/net_profile.c` | 296 | 13.4 | Network profile loader. |
| `src/net_profile.h` | 18 | 0.6 | Network profile API. |
| `src/rom.c` | 1069 | 45.2 | ROM HLE routines (Cache_Read_*, _UserExceptionVector, Flash/UART helpers). |
| `src/soc.c` | 492 | 19.5 | Memory map, MMIO dispatch, event scheduler, reset/power-on only. |
| `src/soc_internal.h` | 15 | 0.8 | Internal SoC backing arrays/helpers shared with components. |
| `src/storage_trace.h` | 13 | 0.6 | Test / example / support file. |
| `src/vkz_wasm.c` | 58 | 2.1 | Test / example / support file. |
| `tests/chip_profile.c` | 84 | 3.2 | Test / example / support file. |
| `tests/core.c` | 268 | 13.8 | Test / example / support file. |
| `tests/esp32_glue.c` | 122 | 5.4 | Test / example / support file. |
| `tests/esp32_periph.c` | 403 | 18.3 | Test / example / support file. |
| `tests/esp32_spi_display.c` | 96 | 3.7 | Test / example / support file. |
| `tests/esp32_spi_i2s.c` | 188 | 7.6 | Test / example / support file. |
| `tests/flasher_log.mjs` | 87 | 3.8 | Test / example / support file. |
| `tests/flasher_xz.mjs` | 170 | 9.4 | Page's flashSegmentXz() + JS encoder + stub running in the emulator, flash contents compared. |
| `tests/host_dns.c` | 288 | 11.0 | Test / example / support file. |
| `tests/host_net.c` | 61 | 1.9 | Test / example / support file. |
| `tests/i2s_slc.c` | 257 | 10.5 | Test / example / support file. |
| `tests/icache.c` | 127 | 5.4 | Test / example / support file. |
| `tests/lzma_enc.mjs` | 23 | 1.8 | Checks stock xz decodes the JS LZMA encoder's output. |
| `tests/mac.c` | 62 | 3.2 | Test / example / support file. |
| `tests/net.c` | 295 | 20.9 | Test / example / support file. |
| `tests/peripherals.c` | 590 | 26.5 | Test / example / support file. |
| `tests/predecode.c` | 109 | 5.4 | Test / example / support file. |
| `tests/relocate_boot.mjs` | 55 | 4.3 | Boots the tft scroller with a destroyed rodata sector, original vs relocated frame. |
| `tests/relocate_unit.mjs` | 19 | 1.2 | Test / example / support file. |
| `tests/rtc.c` | 88 | 3.7 | Test / example / support file. |
| `tests/scheduler.c` | 75 | 2.7 | Test / example / support file. |
| `tests/shift_page.mjs` | 42 | 3.3 | Test / example / support file. |
| `tests/spiflash.c` | 434 | 21.5 | Test / example / support file. |
| `tests/test_chip_cli.py` | 61 | 3.0 | Test / example / support file. |
| `tests/test_esp32.py` | 245 | 14.3 | esp32emu tests: selftest, image formats, cycle model round trip, profiler, CPENABLE. |
| `tests/test_esp32_cache.c` | 99 | 5.5 | Test / example / support file. |
| `tests/test_esp32_ui.py` | 105 | 5.3 | Test / example / support file. |
| `tests/test_gpio_expander.c` | 301 | 8.8 | Test / example / support file. |
| `tests/test_gui.py` | 1059 | 55.1 | Test / example / support file. |
| `tests/test_hwtest19.py` | 51 | 2.1 | Test / example / support file. |
| `tests/test_hwtest20.py` | 47 | 1.8 | Test / example / support file. |
| `tests/test_hwtest21.py` | 44 | 1.7 | Test / example / support file. |
| `tests/test_hwtest22.py` | 39 | 1.4 | Test / example / support file. |
| `tests/test_icache_spi.c` | 248 | 9.9 | Test / example / support file. |
| `tests/test_network_profile.py` | 189 | 8.6 | Test / example / support file. |
| `tests/test_network_services.py` | 172 | 9.6 | Test / example / support file. |
| `tests/test_profile_esp32.py` | 59 | 2.4 | Test / example / support file. |
| `tests/test_profiler.c` | 289 | 9.5 | Test / example / support file. |
| `tests/test_reference_build.py` | 40 | 1.8 | Test / example / support file. |
| `tests/test_runner.py` | 218 | 9.7 | Test / example / support file. |
| `tests/test_ssd1306_scan.c` | 83 | 3.9 | Test / example / support file. |
| `tests/test_tools.py` | 412 | 24.1 | Test / example / support file. |
| `tests/test_trace_profiles.py` | 163 | 6.8 | Test / example / support file. |
| `tests/test_usb_ls.c` | 189 | 8.0 | Test / example / support file. |
| `tests/test_vkz_csv.c` | 43 | 2.1 | Test / example / support file. |
| `tests/tft_spi.c` | 350 | 14.0 | SPI TFT full-GRAM tests: rotations/offsets, follow vs fixed window, RAMWRC, 12-bit, scroll, modes, flip, backlight. |
| `tests/tft_web.mjs` | 35 | 3.4 | Node check of the ESP32 web worker's TFT model against the same cases. |
| `tests/vkz_web.mjs` | 46 | 2.9 | Test / example / support file. |
| `tests/wasm_jit_test.mjs` | 246 | 10.9 | Test / example / support file. |
| `tests/wasm_site_smoke.mjs` | 114 | 5.6 | Test / example / support file. |
| `tests/watchdog.c` | 155 | 4.8 | Test / example / support file. |
| `tests/xzstub_emu.py` | 126 | 6.0 | Flashes real images through the xz stub in the emulator using xz-made streams. |
| `tools/esp32_cycle_compare.py` | 91 | 3.8 | Compare HWTEST23 board/emulator logs; derive an esp32emu --cycle-model file. |
| `tools/esp32_elf2image.py` | 92 | 3.5 | Minimal ESP32 ELF -> app image (.bin for 0x10000), stdlib only. |
| `tools/esp32_hwtest24_report.py` | 169 | 8.2 | Test / example / support file. |
| `tools/esp32_rom_vectors.sh` | 17 | 0.9 | Test / example / support file. |
| `tools/gen_code_map.py` | 197 | 12.8 | Test / example / support file. |
| `tools/relocate.mjs` | 41 | 4.0 | Test / example / support file. |
| `tools/xzstub/embed.py` | 28 | 1.6 | Writes gui/xz_stub.js from the stub build. |
| `tools/xzstub/host_test.c` | 60 | 2.2 | Host test for the decoder against `xz --format=lzma`. |
| `tools/xzstub/lzma_dec.c` | 168 | 6.0 | Streaming LZMA1 decoder used by the stub (one symbol per call). |
| `tools/xzstub/lzma_dec.h` | 34 | 1.8 | Test / example / support file. |
| `tools/xzstub/xzstub.c` | 440 | 17.6 | ESP8266 RAM stub: SLIP over UART, LZMA decode, sector-wise flash write with skip/block erase, CRC-32. |
