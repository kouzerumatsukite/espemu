# esp8266emu: GNU C11 with GCC or clang, no dependencies beyond libc/libm
# (WSL Ubuntu: gcc + make; macOS: the Xcode command line tools).
CC ?= gcc
# GCC picks its own LTO job count; clang, the cc of macOS, takes plain -flto.
LTO := $(if $(findstring clang,$(shell $(CC) --version 2>/dev/null)),-flto,-flto=auto)
CFLAGS ?= -O3 $(LTO) -g -std=gnu11 -Wall -Wextra -Wno-unused-parameter -Wno-sign-compare -Isrc
NET_SRC = src/net.c src/net_profile.c src/host_net.c src/host_dns.c
COMPONENTS_SRC = src/components/tft_spi.c src/components/spi_flash_chip.c src/components/i2s_slc.c \
	src/components/uart.c src/components/gpio.c src/components/rtc.c src/components/timers.c src/components/watchdog.c \
	src/components/spi0_flash.c src/components/hspi.c src/components/ssd1306.c src/components/png_writer.c \
	src/components/dport_mac.c src/components/icache.c src/components/icache_prof.c src/components/line_prof.c src/components/wasm_jit_bridge.c src/components/buzzer.c src/components/logic_analyzer.c src/components/gpio_export.c src/components/vkz.c src/components/vkz_vcd.c src/components/gpio_expander.c src/components/clock.c src/components/usb_ls.c
SRC = src/cpu.c src/soc.c src/rom.c src/crypto.c src/main.c src/chip_profile.c $(COMPONENTS_SRC) $(NET_SRC)
HEADERS = $(wildcard src/*.h src/components/*.h)
# Classic ESP32 (LX6) runner with the cycle model: separate binary, shares no code with the ESP8266 emulator.
# Wildcards: a thread adds files under src/esp32/ or src/components/esp32_*.c without touching this line.
ESP32_SRC = $(wildcard src/esp32/*.c src/components/esp32_*.c) src/components/tft_spi.c src/components/ssd1306.c src/components/png_writer.c
ESP32_HEADERS = $(wildcard src/esp32/*.h src/components/esp32_*.h) src/esp32/rom/vectors.inc
EXE := $(if $(filter Windows_NT,$(OS)),.exe,)
WIN_GUI_LDFLAGS := $(if $(filter Windows_NT,$(OS)),-mconsole -lcomdlg32,)
OUT = build/esp8266emu$(EXE)
GUI_OUT = build/esp8266emu-gui$(EXE)
TEST_CFLAGS ?= -O1 -g -std=gnu11 -Wall -Wextra -Wno-unused-parameter -Wno-sign-compare -fsanitize=address,undefined -fno-sanitize-recover=all
SLIRP_CFLAGS ?= $(shell pkg-config --cflags slirp 2>/dev/null)
SLIRP_LIBS ?= $(shell pkg-config --libs slirp 2>/dev/null)
SDL2_CFLAGS ?= $(shell pkg-config --cflags sdl2 2>/dev/null)
SDL2_LIBS ?= $(shell pkg-config --libs sdl2 2>/dev/null)
EMCC ?= emcc
WASM_SITE ?= build/site
WASM_CFLAGS ?= -O3 -flto -DNDEBUG -std=gnu11 -Wall -Wextra -Wno-unused-parameter -Wno-sign-compare -Isrc -Dmain=emu_original_main
WASM_LDFLAGS ?= \
	-flto \
	-sMODULARIZE=1 \
	-sEXPORT_NAME=createEsp8266Emu \
	-sENVIRONMENT=worker \
	-sALLOW_MEMORY_GROWTH=1 \
	-sALLOW_TABLE_GROWTH=1 \
	-sINITIAL_MEMORY=33619968 \
	-sWASM_BIGINT=1 \
	-sSUPPORT_LONGJMP=wasm \
	-sASSERTIONS=0 \
	-sEXPORTED_FUNCTIONS='["_wasm_boot_mem","_wasm_step","_wasm_cmd","_wasm_flash_ptr","_wasm_flash_size","_wasm_trace_start","_wasm_trace_ptr","_wasm_trace_us","_wasm_trace_stop","_wasm_jit_get_info","_wasm_jit_set_enabled","_malloc","_free"]' \
	-sEXPORTED_RUNTIME_METHODS='["ccall","cwrap","HEAPU8","HEAPU32","wasmMemory","stringToUTF8","lengthBytesUTF8"]'

$(OUT): $(SRC) $(HEADERS)
	@mkdir -p build
	$(CC) $(CFLAGS) -o $@ $(SRC) -lm

build/esp8266emu-net: $(SRC) $(HEADERS)
	@mkdir -p build
	@test -n "$(SLIRP_LIBS)" || { printf '%s\n' 'Install libslirp-dev, libglib2.0-dev and pkg-config, or set SLIRP_CFLAGS and SLIRP_LIBS.' >&2; exit 2; }
	$(CC) $(CFLAGS) -DHAVE_SLIRP $(SLIRP_CFLAGS) -o $@ $(SRC) -lm $(SLIRP_LIBS)

network: build/esp8266emu-net

ESP32_OUT = build/esp32emu$(EXE)
$(ESP32_OUT): $(ESP32_SRC) $(ESP32_HEADERS)
	@mkdir -p build
	$(CC) $(CFLAGS) -Isrc/esp32 -o $@ $(ESP32_SRC) -lm

build/esp32emu-asan: $(ESP32_SRC) $(ESP32_HEADERS)
	@mkdir -p build
	$(CC) $(TEST_CFLAGS) -Isrc -Isrc/esp32 -o $@ $(ESP32_SRC) -lm

build/test-esp32-cache: tests/test_esp32_cache.c src/esp32/cache32.c src/esp32/esp32.h src/esp32/x32_internal.h
	@mkdir -p build
	$(CC) $(TEST_CFLAGS) -Isrc/esp32 -o $@ tests/test_esp32_cache.c src/esp32/cache32.c

esp32: $(ESP32_OUT)

$(GUI_OUT): $(SRC) src/gui_sdl.c $(HEADERS)
	@mkdir -p build
	@test -n "$(SDL2_LIBS)" || { printf '%s\n' 'Install libsdl2-dev (Linux) or mingw-w64-ucrt-x86_64-SDL2 (MSYS2 UCRT64), or set SDL2_CFLAGS and SDL2_LIBS.' >&2; exit 2; }
	$(CC) $(CFLAGS) -DHAVE_SDL2 $(SDL2_CFLAGS) -o $@ $(SRC) src/gui_sdl.c -lm $(SDL2_LIBS) $(WIN_GUI_LDFLAGS)

gui: $(GUI_OUT)

$(WASM_SITE)/esp8266emu.js: $(SRC) $(HEADERS) gui/index.html gui/flasher.html gui/lzma_enc.js gui/xz_stub.js gui/relocate.js gui/shift_trace.js gui/analyzer.html gui/wasm_worker.js gui/wasm_jit.js gui/esp32_worker.js
	@mkdir -p $(WASM_SITE)
	$(EMCC) $(WASM_CFLAGS) $(SRC) -lm $(WASM_LDFLAGS) -o $(WASM_SITE)/esp8266emu.js
	cp gui/index.html $(WASM_SITE)/index.html
	cp gui/flasher.html $(WASM_SITE)/flasher.html
	cp gui/lzma_enc.js $(WASM_SITE)/lzma_enc.js
	cp gui/xz_stub.js $(WASM_SITE)/xz_stub.js
	cp gui/relocate.js $(WASM_SITE)/relocate.js
	cp gui/analyzer.html $(WASM_SITE)/analyzer.html
	cp gui/shift_trace.js $(WASM_SITE)/shift_trace.js
	cp gui/wasm_worker.js $(WASM_SITE)/wasm_worker.js
	cp gui/wasm_jit.js $(WASM_SITE)/wasm_jit.js
	cp gui/esp32_worker.js $(WASM_SITE)/esp32_worker.js
	@for dir in minespclone tft_scroller; do \
		if [ -d "examples/$$dir" ]; then \
			mkdir -p "$(WASM_SITE)/examples/$$dir"; \
			cp -f examples/$$dir/*.bin "$(WASM_SITE)/examples/$$dir/" 2>/dev/null || true; \
			cp -f examples/$$dir/*.zip "$(WASM_SITE)/examples/$$dir/" 2>/dev/null || true; \
		fi; \
	done
	touch $(WASM_SITE)/.nojekyll

VKZ_WASM_FLAGS = -O2 -DNDEBUG -std=gnu11 -Isrc -sMODULARIZE=1 -sEXPORT_NAME=createVkz -sSINGLE_FILE=1 -sENVIRONMENT=web,worker,node \
	-sALLOW_MEMORY_GROWTH=1 -sMAXIMUM_MEMORY=2gb \
	-sEXPORTED_FUNCTIONS='["_vkzw_encode_raw","_vkzw_decode_raw","_vkzw_to_vcd","_vkzw_from_vcd","_vkzw_from_csv","_vkzw_out_len","_vkzw_out_nch","_vkzw_out_rate","_vkzw_error","_vkzw_free","_malloc","_free"]' \
	-sEXPORTED_RUNTIME_METHODS='["HEAPU8","UTF8ToString"]'

# VKZ1 <-> VCD in the browser: one self-contained vkz.js (+ the gui/vkz_api.js promise wrapper)
$(WASM_SITE)/vkz.js: src/vkz_wasm.c src/components/vkz.c src/components/vkz_vcd.c src/components/vkz.h src/components/vkz_vcd.h gui/vkz_api.js
	@mkdir -p $(WASM_SITE)
	$(EMCC) $(VKZ_WASM_FLAGS) src/vkz_wasm.c src/components/vkz.c src/components/vkz_vcd.c -lm -o $@
	cp gui/vkz_api.js $(WASM_SITE)/vkz_api.js

wasm-vkz: $(WASM_SITE)/vkz.js

wasm: $(WASM_SITE)/esp8266emu.js $(WASM_SITE)/vkz.js

build/test-host-net: tests/host_net.c src/host_net.c src/host_dns.c $(HEADERS)
	@mkdir -p build
	@test -n "$(SLIRP_LIBS)" || { printf '%s\n' 'Install libslirp-dev, libglib2.0-dev and pkg-config, or set SLIRP_CFLAGS and SLIRP_LIBS.' >&2; exit 2; }
	$(CC) $(TEST_CFLAGS) -DHAVE_SLIRP $(SLIRP_CFLAGS) -Isrc -o $@ tests/host_net.c src/host_net.c src/host_dns.c $(SLIRP_LIBS)

check-network-backend: build/test-host-net
	ASAN_OPTIONS=detect_leaks=0 build/test-host-net

clean:
	rm -rf build

build/test-host.o: src/main.c $(HEADERS)
	@mkdir -p build
	$(CC) $(TEST_CFLAGS) -Isrc -Dmain=emu_original_main -c $< -o $@

# CPU-independent ESP32 peripheral library (also linked into esp32emu through src/esp32/devlib32.c)
ESP32_LIB_SRC = $(addprefix src/components/esp32_,periph.c dport.c rtc.c uart.c gpio.c timg.c i2c.c ledc.c efuse.c dma.c)
build/test-esp32-periph: tests/esp32_periph.c $(ESP32_LIB_SRC) $(wildcard src/components/esp32_periph*.h)
	@mkdir -p build
	$(CC) $(TEST_CFLAGS) -Isrc -Isrc/esp32 -o $@ tests/esp32_periph.c $(ESP32_LIB_SRC)

build/test-esp32-glue: tests/esp32_glue.c $(ESP32_SRC) $(ESP32_HEADERS)
	@mkdir -p build
	$(CC) $(TEST_CFLAGS) -Isrc -Isrc/esp32 -Dmain=x32_main_unused -c src/esp32/main32.c -o build/esp32-main-unused.o
	$(CC) $(TEST_CFLAGS) -Isrc -Isrc/esp32 -o $@ tests/esp32_glue.c $(filter-out src/esp32/main32.c,$(ESP32_SRC)) build/esp32-main-unused.o -lm

build/test-peripherals: tests/peripherals.c $(SRC) src/emu.h build/test-host.o
	$(CC) $(TEST_CFLAGS) -Isrc -o $@ tests/peripherals.c src/cpu.c src/soc.c src/rom.c src/crypto.c src/chip_profile.c $(COMPONENTS_SRC) $(NET_SRC) build/test-host.o -lm

build/test-tft-spi: tests/tft_spi.c $(SRC) src/emu.h build/test-host.o
	$(CC) $(TEST_CFLAGS) -Isrc -o $@ tests/tft_spi.c src/cpu.c src/soc.c src/rom.c src/crypto.c src/chip_profile.c $(COMPONENTS_SRC) $(NET_SRC) build/test-host.o -lm

build/test-core: tests/core.c $(SRC) src/emu.h src/crypto.h build/test-host.o
	$(CC) $(TEST_CFLAGS) -Isrc -o $@ tests/core.c src/soc.c src/crypto.c src/chip_profile.c $(COMPONENTS_SRC) $(NET_SRC) build/test-host.o -lm

build/test-scheduler: tests/scheduler.c $(SRC) src/emu.h build/test-host.o
	$(CC) $(TEST_CFLAGS) -Isrc -o $@ tests/scheduler.c src/cpu.c src/soc.c src/rom.c src/crypto.c src/chip_profile.c $(COMPONENTS_SRC) $(NET_SRC) build/test-host.o -lm

build/test-mac: tests/mac.c $(SRC) src/emu.h build/test-host.o
	$(CC) $(TEST_CFLAGS) -Isrc -o $@ tests/mac.c src/cpu.c src/soc.c src/rom.c src/crypto.c src/chip_profile.c $(COMPONENTS_SRC) $(NET_SRC) build/test-host.o -lm

build/test-predecode: tests/predecode.c $(SRC) src/emu.h build/test-host.o
	$(CC) $(TEST_CFLAGS) -Isrc -o $@ tests/predecode.c src/soc.c src/rom.c src/crypto.c src/chip_profile.c $(COMPONENTS_SRC) $(NET_SRC) build/test-host.o -lm

build/test-icache: tests/icache.c $(SRC) src/emu.h build/test-host.o
	$(CC) $(TEST_CFLAGS) -Isrc -o $@ tests/icache.c src/cpu.c src/soc.c src/rom.c src/crypto.c src/chip_profile.c $(COMPONENTS_SRC) $(NET_SRC) build/test-host.o -lm

build/test-profiler: tests/test_profiler.c $(SRC) src/emu.h build/test-host.o
	$(CC) $(TEST_CFLAGS) -Isrc -o $@ tests/test_profiler.c src/cpu.c src/soc.c src/rom.c src/crypto.c src/chip_profile.c $(COMPONENTS_SRC) $(NET_SRC) build/test-host.o -lm

build/test-spiflash: tests/spiflash.c $(SRC) src/emu.h build/test-host.o
	$(CC) $(TEST_CFLAGS) -Isrc -o $@ tests/spiflash.c src/cpu.c src/soc.c src/rom.c src/crypto.c src/chip_profile.c $(COMPONENTS_SRC) $(NET_SRC) build/test-host.o -lm

build/test-watchdog: tests/watchdog.c $(SRC) src/emu.h build/test-host.o
	$(CC) $(TEST_CFLAGS) -Isrc -o $@ tests/watchdog.c src/cpu.c src/soc.c src/rom.c src/crypto.c src/chip_profile.c $(COMPONENTS_SRC) $(NET_SRC) build/test-host.o -lm

build/test-i2s-slc: tests/i2s_slc.c $(SRC) src/emu.h build/test-host.o
	$(CC) $(TEST_CFLAGS) -Isrc -o $@ tests/i2s_slc.c src/cpu.c src/soc.c src/rom.c src/crypto.c src/chip_profile.c $(COMPONENTS_SRC) $(NET_SRC) build/test-host.o -lm
build/test-rtc: tests/rtc.c $(SRC) src/emu.h build/test-host.o
	$(CC) $(TEST_CFLAGS) -Isrc -o $@ tests/rtc.c src/cpu.c src/soc.c src/rom.c src/crypto.c src/chip_profile.c $(COMPONENTS_SRC) $(NET_SRC) build/test-host.o -lm

build/test-chip-profile: tests/chip_profile.c src/chip_profile.c src/chip_profile.h
	@mkdir -p build
	$(CC) $(TEST_CFLAGS) -Isrc -o $@ tests/chip_profile.c src/chip_profile.c

build/test-icache-spi: tests/test_icache_spi.c src/components/icache.c src/components/icache_prof.c src/components/line_prof.c src/components/spi0_flash.c src/components/spi_flash_chip.c src/components/gpio_export.c src/components/vkz.c src/emu.h
	@mkdir -p build
	$(CC) $(TEST_CFLAGS) -Isrc -o $@ tests/test_icache_spi.c src/components/icache.c src/components/icache_prof.c src/components/line_prof.c src/components/spi0_flash.c src/components/spi_flash_chip.c src/components/gpio_export.c src/components/vkz.c

build/test-vkz-csv: tests/test_vkz_csv.c src/components/vkz.c src/components/vkz_vcd.c src/components/vkz.h src/components/vkz_vcd.h
	@mkdir -p build
	$(CC) $(TEST_CFLAGS) -Isrc -o $@ tests/test_vkz_csv.c src/components/vkz.c src/components/vkz_vcd.c -lm

build/test-gpio-expander: tests/test_gpio_expander.c src/components/gpio_expander.c src/components/gpio_export.c src/components/vkz.c src/emu.h
	@mkdir -p build
	$(CC) $(TEST_CFLAGS) -Isrc -o $@ tests/test_gpio_expander.c src/components/gpio_expander.c src/components/gpio_export.c src/components/vkz.c

build/test-usb-ls: tests/test_usb_ls.c src/components/usb_ls.c src/components/usb_ls.h src/emu.h
	@mkdir -p build
	$(CC) $(TEST_CFLAGS) -Isrc -o $@ tests/test_usb_ls.c src/components/usb_ls.c

build/test-ssd1306-scan: tests/test_ssd1306_scan.c src/components/ssd1306.c src/components/ssd1306.h src/emu.h
	@mkdir -p build
	$(CC) $(TEST_CFLAGS) -Isrc -o $@ tests/test_ssd1306_scan.c src/components/ssd1306.c -lm

build/test-net: tests/net.c src/net.c src/net_profile.c $(HEADERS)
	@mkdir -p build
	$(CC) $(TEST_CFLAGS) -Isrc -o $@ tests/net.c src/net.c src/net_profile.c

build/test-esp32-spi-i2s: tests/esp32_spi_i2s.c $(filter-out src/esp32/main32.c,$(ESP32_SRC)) $(ESP32_HEADERS) src/emu.h
	@mkdir -p build
	$(CC) $(TEST_CFLAGS) -Isrc -Isrc/esp32 -o $@ tests/esp32_spi_i2s.c $(filter-out src/esp32/main32.c,$(ESP32_SRC)) -lm

build/test-esp32-spi-display: tests/esp32_spi_display.c $(filter-out src/esp32/main32.c,$(ESP32_SRC)) $(ESP32_HEADERS) src/emu.h
	@mkdir -p build
	$(CC) $(TEST_CFLAGS) -Isrc -Isrc/esp32 -o $@ tests/esp32_spi_display.c $(filter-out src/esp32/main32.c,$(ESP32_SRC)) -lm

build/test-host-dns: tests/host_dns.c src/host_dns.c src/host_dns.h
	@mkdir -p build
	$(CC) $(TEST_CFLAGS) -Isrc -o $@ tests/host_dns.c src/host_dns.c

test: $(OUT) build/test-peripherals build/test-tft-spi build/test-core build/test-scheduler build/test-mac build/test-predecode build/test-watchdog build/test-i2s-slc build/test-icache build/test-profiler build/test-icache-spi build/test-vkz-csv build/test-gpio-expander build/test-usb-ls build/test-ssd1306-scan build/test-rtc build/test-spiflash build/test-chip-profile build/test-net build/test-host-dns $(ESP32_OUT) build/esp32emu-asan build/test-esp32-periph build/test-esp32-glue build/test-esp32-cache build/test-esp32-spi-i2s build/test-esp32-spi-display
	ASAN_OPTIONS=detect_leaks=0 build/test-esp32-periph
	ASAN_OPTIONS=detect_leaks=0 build/test-esp32-glue
	ASAN_OPTIONS=detect_leaks=0 build/test-esp32-cache
	ASAN_OPTIONS=detect_leaks=0 build/test-esp32-spi-i2s
	ASAN_OPTIONS=detect_leaks=0 build/test-esp32-spi-display
	ASAN_OPTIONS=detect_leaks=0 build/test-peripherals
	ASAN_OPTIONS=detect_leaks=0 build/test-tft-spi
	@if command -v node >/dev/null 2>&1; then node tests/tft_web.mjs; else echo "tft_web: skipped (no node)"; fi
	@if command -v node >/dev/null 2>&1; then node tests/flasher_log.mjs; else echo "flasher_log: skipped (no node)"; fi
	@if command -v node >/dev/null 2>&1; then node tests/lzma_enc.mjs && node tests/flasher_xz.mjs && node tests/relocate_unit.mjs && node tests/relocate_boot.mjs && node tests/shift_page.mjs; else echo "flasher_xz: skipped (no node)"; fi
	ASAN_OPTIONS=detect_leaks=0 build/test-core
	ASAN_OPTIONS=detect_leaks=0 build/test-scheduler
	ASAN_OPTIONS=detect_leaks=0 build/test-mac
	ASAN_OPTIONS=detect_leaks=0 build/test-predecode
	ASAN_OPTIONS=detect_leaks=0 build/test-watchdog
	ASAN_OPTIONS=detect_leaks=0 build/test-i2s-slc
	ASAN_OPTIONS=detect_leaks=0 build/test-icache
	ASAN_OPTIONS=detect_leaks=0 build/test-profiler
	ASAN_OPTIONS=detect_leaks=0 build/test-icache-spi
	ASAN_OPTIONS=detect_leaks=0 build/test-vkz-csv
	ASAN_OPTIONS=detect_leaks=0 build/test-gpio-expander
	ASAN_OPTIONS=detect_leaks=0 build/test-usb-ls
	ASAN_OPTIONS=detect_leaks=0 build/test-ssd1306-scan
	ASAN_OPTIONS=detect_leaks=0 build/test-spiflash
	ASAN_OPTIONS=detect_leaks=0 build/test-rtc
	ASAN_OPTIONS=detect_leaks=0 build/test-chip-profile
	ASAN_OPTIONS=detect_leaks=0 build/test-net
	ASAN_OPTIONS=detect_leaks=0 build/test-host-dns
	python3 -I scripts/mask.py
	python3 -I tests/test_gui.py
	python3 -I tests/test_tools.py
	python3 -I tests/test_chip_cli.py
	python3 -I tests/test_network_profile.py
	python3 -I tests/test_network_services.py
	python3 -I tests/test_reference_build.py
	python3 -I tests/test_runner.py
	python3 -I tests/test_trace_profiles.py
	python3 -I tests/test_profile_esp32.py
	python3 -I tests/test_hwtest19.py
	python3 -I tests/test_hwtest20.py
	python3 -I tests/test_hwtest21.py
	python3 -I tests/test_hwtest22.py
	ASAN_OPTIONS=detect_leaks=0 python3 -I tests/test_esp32.py
	python3 -I tests/test_esp32_ui.py

check: $(OUT) test
	python3 -I scripts/watchdog_check.py --out build/watchdog-check.json

.PHONY: clean test check network gui wasm wasm-vkz check-network-backend esp32
