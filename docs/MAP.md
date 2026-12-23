# Code Map (`docs/MAP.md`)

Generated 2026-12-22 23:56 UTC by `tools/gen_code_map.py` (fingerprint `02449217b2ea`). Read this first, then open only the target file or line range.

## Architecture (1 paragraph)

`src/cpu.c` (Xtensa LX106) and `src/rom.c` drive `src/soc.c` (memory map, MMIO dispatch, event scheduler, reset). Every peripheral lives in `src/components/*.c` with static state and `*_reset/*_read/*_write/*_due/*_event` hooks. `src/main.c` wraps it with CLI flags, JSON events, and either the native SDL2 GUI (`src/gui_sdl.c`) or stdin/stdout bridged by `gui/server.py` (local) / `gui/wasm_worker.js` (WASM). In the browser (`gui/index.html`), switching to ESP32/S3/C3/C6/P4 routes to `gui/esp32_worker.js` (Espressif `esp-emu` WASM co-sim with JS-emulated SSD1306 + SPI TFT and 10 virtual modules).

## Where to look

| Topic | File / Symbol |
| --- | --- |
| Memory map, MMIO dispatch, event order | src/soc.c (peri_read/peri_write/soc_events), src/soc_internal.h |
| Add a new peripheral | src/components/<name>.{h,c} → add to COMPONENTS_SRC in Makefile → hook in src/soc.c → test in tests/ |
| SPI TFT (ST7735/ST7789/ILI9341/ILI9488/GC9A01/ST7796) | src/components/tft_spi.{h,c}, gui/esp32_worker.js (st), gui/wasm_worker.js (case 'st7735'), tests/tft_spi.c, tests/tft_web.mjs |
| SSD1306 OLED (I2C/SPI/mixing) | src/components/ssd1306.{h,c}, gui/esp32_worker.js (ssd) |
| HSPI / SPI_FWRITE_DUAL / MISO slave | src/components/hspi.{h,c} |
| Web UI TFT/OLED controls & dropdowns | gui/index.html (#dispcard, TFT_VARIANTS, TFT_CTRL_RES, filterTftDropdowns) |
| ESP32 co-sim & virtual modules | gui/esp32_worker.js, scripts/fetch_esp_emu.sh |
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

## Files

| File | Lines | KB | Purpose |
| --- | ---: | ---: | --- |
| `.github/workflows/wasm-pages.yml` | 78 | 2.1 | CI builds, smoke-tests, and deploys build/site (including pinned esp-emu). |
| `Makefile` | 199 | 11.7 | Native (make, make gui, make network), check, and WASM (make wasm) build. |
| `examples/tft_scroller/TFT_eSPI.h` | 69 | 3.0 | Test / example / support file. |
| `examples/tft_scroller/build.sh` | 19 | 1.4 | Test / example / support file. |
| `examples/tft_scroller/main_scroller.cpp` | 9 | 0.3 | Test / example / support file. |
| `gui/analyzer.html` | 1724 | 87.1 | Test / example / support file. |
| `gui/esp32_worker.js` | 996 | 34.1 | ESM worker bridging Espressif esp-emu WASM co-sim (SSD1306/TFT/modules). |
| `gui/flasher.html` | 2022 | 90.9 | Web Serial ROM-SLIP flasher (synced from Minespclone). |
| `gui/index.html` | 6112 | 305.8 | Zero-build SPA web UI (ESP8266/ESP32 switch, TFT/OLED, Signals/LA, console). |
| `gui/server.py` | 1491 | 67.6 | Zero-dep Python stdlib HTTP/SSE server for native CLI. |
| `gui/vkz_api.js` | 61 | 3.7 | Test / example / support file. |
| `gui/wasm_jit.js` | 1373 | 61.6 | Test / example / support file. |
| `gui/wasm_worker.js` | 530 | 16.9 | Web worker for native ESP8266 WASM build. |
| `scripts/build_reference.py` | 314 | 13.7 | Test / example / support file. |
| `scripts/elfsyms.py` | 36 | 1.5 | Test / example / support file. |
| `scripts/evidence.py` | 140 | 6.2 | Test / example / support file. |
| `scripts/fetch_esp_emu.sh` | 22 | 0.7 | Fetches esp-emu WASM runtime & virtual modules into build/site/esp32. |
| `scripts/mask.py` | 151 | 7.0 | Test / example / support file. |
| `scripts/network_check.py` | 679 | 31.2 | Test / example / support file. |
| `scripts/network_profile.py` | 259 | 12.2 | Test / example / support file. |
| `scripts/ota_rehearsal.py` | 189 | 9.6 | Test / example / support file. |
| `scripts/prof.py` | 18 | 0.7 | Test / example / support file. |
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
| `src/components/gpio.c` | 233 | 8.6 | GPIO, GPIO16, IO_MUX, sigma-delta, pin levels, soc_set_input. |
| `src/components/gpio.h` | 23 | 1.2 | GPIO component hooks. |
| `src/components/gpio_expander.c` | 342 | 10.8 | Test / example / support file. |
| `src/components/gpio_expander.h` | 49 | 1.9 | Test / example / support file. |
| `src/components/gpio_export.c` | 595 | 21.9 | Test / example / support file. |
| `src/components/gpio_export.h` | 53 | 2.8 | Test / example / support file. |
| `src/components/hspi.c` | 217 | 10.1 | SPI1 master (MOSI/MISO, DOUTDIN, dual/quad, SPI_FWRITE_DUAL, clock timing). |
| `src/components/hspi.h` | 12 | 0.5 | HSPI component hooks. |
| `src/components/i2s_slc.c` | 494 | 17.6 | I2S + SLC DMA (128-word FIFOs, descriptor chains, INUM_SLC). |
| `src/components/i2s_slc.h` | 35 | 1.8 | I2S/SLC hooks. |
| `src/components/icache.c` | 127 | 5.5 | Flash instruction cache (DPORT 0x0C/0x24, miss ticks). |
| `src/components/icache.h` | 6 | 0.2 | icache hooks. |
| `src/components/icache_prof.c` | 469 | 13.7 | Test / example / support file. |
| `src/components/icache_prof.h` | 98 | 2.8 | Test / example / support file. |
| `src/components/logic_analyzer.c` | 333 | 11.9 | Logic analyzer ring buffer, divider, trigger, duration cap. |
| `src/components/logic_analyzer.h` | 5 | 0.2 | Logic analyzer hooks. |
| `src/components/png_writer.c` | 108 | 3.5 | Zero-dep PNG writer for TFT/OLED snapshots. |
| `src/components/rtc.c` | 88 | 3.9 | RTC timer (absolute E.tick), deep sleep (0x708/0x744), wake. |
| `src/components/rtc.h` | 13 | 0.6 | RTC component hooks. |
| `src/components/spi0_flash.c` | 319 | 14.9 | SPI0 flash controller & spi_flash_* helpers. |
| `src/components/spi0_flash.h` | 17 | 1.0 | SPI0 flash controller API. |
| `src/components/spi_flash_chip.c` | 109 | 4.1 | SPI flash chip model (commands, status/QE/WEL, USR path). |
| `src/components/spi_flash_chip.h` | 25 | 1.2 | SPI flash chip API. |
| `src/components/ssd1306.c` | 530 | 19.0 | I2C/SPI/bit-bang SSD1306 OLED with 1/2/3/4-bit mixing. |
| `src/components/ssd1306.h` | 9 | 0.3 | SSD1306 component hooks. |
| `src/components/tft_spi.c` | 591 | 22.2 | MIPI DBI SPI TFT (ST7735/ST7789/ILI9341/ILI9488/GC9A01/ST7796): full GRAM, MADCTL MV/MX/MY, glass window, scroll/partial/idle/sleep, 12/16/18-bit, flip, backlight. |
| `src/components/tft_spi.h` | 45 | 1.6 | SPI TFT constants (TFT_MAX_W/H, TFT_CTRL_*, TFT_FLIP_*), bus hooks & GRAM helpers. |
| `src/components/timers.c` | 137 | 4.6 | FRC1/FRC2 hardware timers. |
| `src/components/timers.h` | 10 | 0.4 | Timer component hooks. |
| `src/components/uart.c` | 320 | 13.9 | UART0/1 timing, 128B FIFOs, loopback, errors, break, autobaud. |
| `src/components/uart.h` | 10 | 0.5 | UART component hooks. |
| `src/components/vkz.c` | 601 | 26.3 | Test / example / support file. |
| `src/components/vkz.h` | 34 | 2.6 | Test / example / support file. |
| `src/components/vkz_vcd.c` | 321 | 15.3 | Test / example / support file. |
| `src/components/vkz_vcd.h` | 20 | 1.2 | Test / example / support file. |
| `src/components/wasm_jit_bridge.c` | 169 | 6.3 | Test / example / support file. |
| `src/components/wasm_jit_bridge.h` | 53 | 1.6 | Test / example / support file. |
| `src/components/watchdog.c` | 89 | 2.4 | Hardware WDT. |
| `src/components/watchdog.h` | 13 | 0.4 | Watchdog hooks. |
| `src/cpu.c` | 993 | 41.8 | Xtensa LX106 interpreter, disassembler, breakpoints, PC profiler. |
| `src/crypto.c` | 195 | 8.6 | Minimal crypto stubs for SDK Wi-Fi/TLS. |
| `src/crypto.h` | 15 | 1.0 | Test / example / support file. |
| `src/emu.h` | 480 | 22.8 | Public structs & C API (CPU, SoC, displays, buzzers, LA, console, debugger). |
| `src/gui_sdl.c` | 4021 | 194.7 | Native SDL2 GUI, audio mixer, 9-tab debugger, serial KB/mouse capture. |
| `src/host_dns.c` | 313 | 10.7 | Local DNS responder for virtual network. |
| `src/host_dns.h` | 19 | 0.9 | Local DNS API. |
| `src/host_net.c` | 245 | 8.1 | libslirp host networking backend. |
| `src/host_net.h` | 10 | 0.4 | Host networking API. |
| `src/main.c` | 2974 | 127.3 | CLI runner, stdin cmd loop, JSON events (disp/buzz/la/pins), SDL2 host loop. |
| `src/net.c` | 355 | 15.3 | Virtual Wi-Fi/net stack glue. |
| `src/net.h` | 48 | 1.9 | Virtual net stack API. |
| `src/net_profile.c` | 296 | 13.4 | Network profile loader. |
| `src/net_profile.h` | 18 | 0.6 | Network profile API. |
| `src/rom.c` | 996 | 41.6 | ROM HLE routines (Cache_Read_*, _UserExceptionVector, Flash/UART helpers). |
| `src/soc.c` | 380 | 13.9 | Memory map, MMIO dispatch, event scheduler, reset/power-on only. |
| `src/soc_internal.h` | 15 | 0.8 | Internal SoC backing arrays/helpers shared with components. |
| `src/vkz_wasm.c` | 58 | 2.1 | Test / example / support file. |
| `tests/chip_profile.c` | 84 | 3.2 | Test / example / support file. |
| `tests/core.c` | 268 | 13.8 | Test / example / support file. |
| `tests/flasher_log.mjs` | 87 | 3.8 | Test / example / support file. |
| `tests/host_dns.c` | 288 | 11.0 | Test / example / support file. |
| `tests/host_net.c` | 61 | 1.9 | Test / example / support file. |
| `tests/i2s_slc.c` | 257 | 10.5 | Test / example / support file. |
| `tests/icache.c` | 127 | 5.4 | Test / example / support file. |
| `tests/mac.c` | 62 | 3.2 | Test / example / support file. |
| `tests/net.c` | 295 | 20.9 | Test / example / support file. |
| `tests/peripherals.c` | 468 | 19.4 | Test / example / support file. |
| `tests/predecode.c` | 109 | 5.2 | Test / example / support file. |
| `tests/rtc.c` | 88 | 3.7 | Test / example / support file. |
| `tests/scheduler.c` | 75 | 2.7 | Test / example / support file. |
| `tests/spiflash.c` | 238 | 11.0 | Test / example / support file. |
| `tests/test_chip_cli.py` | 59 | 2.9 | Test / example / support file. |
| `tests/test_gpio_expander.c` | 301 | 8.8 | Test / example / support file. |
| `tests/test_gui.py` | 1054 | 54.8 | Test / example / support file. |
| `tests/test_hwtest19.py` | 51 | 2.1 | Test / example / support file. |
| `tests/test_icache_spi.c` | 208 | 8.1 | Test / example / support file. |
| `tests/test_network_profile.py` | 189 | 8.6 | Test / example / support file. |
| `tests/test_network_services.py` | 172 | 9.6 | Test / example / support file. |
| `tests/test_profiler.c` | 289 | 9.5 | Test / example / support file. |
| `tests/test_reference_build.py` | 40 | 1.8 | Test / example / support file. |
| `tests/test_runner.py` | 206 | 9.1 | Test / example / support file. |
| `tests/test_tools.py` | 412 | 24.1 | Test / example / support file. |
| `tests/test_vkz_csv.c` | 43 | 2.1 | Test / example / support file. |
| `tests/tft_spi.c` | 350 | 14.0 | SPI TFT full-GRAM tests: rotations/offsets, follow vs fixed window, RAMWRC, 12-bit, scroll, modes, flip, backlight. |
| `tests/tft_web.mjs` | 35 | 3.4 | Node check of the ESP32 web worker's TFT model against the same cases. |
| `tests/vkz_web.mjs` | 46 | 2.9 | Test / example / support file. |
| `tests/wasm_jit_test.mjs` | 246 | 10.9 | Test / example / support file. |
| `tests/wasm_site_smoke.mjs` | 114 | 5.6 | Test / example / support file. |
| `tests/watchdog.c` | 155 | 4.8 | Test / example / support file. |
