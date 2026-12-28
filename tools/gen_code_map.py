#!/usr/bin/env python3
"""Generate docs/MAP.md — a compact, token-lean mental model for agents."""

import hashlib
import os
import re
from datetime import datetime, timezone

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
OUT = os.path.join(ROOT, "docs", "MAP.md")

INDEX_DIRS = ["src", "src/components", "src/esp32", "gui", "scripts", "tests", "examples/tft_scroller", "examples/esp32/selftest", "examples/esp32/hwtest_cycles", "tools", "tools/xzstub"]
INDEX_EXTS = {".c", ".h", ".js", ".mjs", ".py", ".sh", ".html", ".cpp", ".S"}
EXTRA_FILES = ["Makefile", ".github/workflows/wasm-pages.yml"]

PURPOSES = {
    "src/esp32/esp32.h": "Classic ESP32 (LX6) runner: memory map, CPU state, cycle cost table (x32_costs), API of the esp32 files.",
    "src/esp32/x32_internal.h": "Glue between the ESP32 runner files (issue cycle, fault longjmp, log).",
    "src/esp32/cpu32.c": "Xtensa LX6 interpreter (windows, loops, FPU, booleans) with the scoreboard cycle model; exceptions, interrupts, CCOMPARE.",
    "src/esp32/mem32.c": "ESP32 memory map, flash MMU, PRO CPU flash cache model and refill timing, peripheral bus waits.",
    "src/esp32/periph32.c": "ESP32 UART0 (FIFO timing), clock registers, MMU table, GPIO out, SPI2/SPI3 busy time.",
    "src/esp32/rom32.c": "ESP32 mask ROM: window vectors (rom/vectors.S) and C versions of ets_printf, SPIRead, ets_delay_us, ...",
    "src/esp32/boot32.c": "ESP32 image loading (flash image + partition table, app image, ELF) and ELF symbols.",
    "src/esp32/prof32.c": "ESP32 cycle profiler: per address by cost category, call tree (self/inclusive), folded stacks.",
    "src/esp32/main32.c": "esp32emu CLI: run limits, --cycle-model, --prof*, run summary.",
    "src/esp32/rom/vectors.S": "Window overflow/underflow handlers assembled into the emulated ESP32 ROM.",
    "examples/esp32/selftest/selftest.c": "ESP32 instruction-result checks (windows, loops, div, FPU div/sqrt, S32C1I, ROM helpers).",
    "examples/esp32/hwtest_cycles/hwtest_cycles.c": "HWTEST23: CCOUNT cycles per instruction class on a real ESP32 and in esp32emu.",
    "examples/esp32/hwtest_cycles/bench.S": "HWTEST23 benchmark loops (one instruction class per function).",
    "tools/esp32_cycle_compare.py": "Compare HWTEST23 board/emulator logs; derive an esp32emu --cycle-model file.",
    "tools/esp32_elf2image.py": "Minimal ESP32 ELF -> app image (.bin for 0x10000), stdlib only.",
    "tests/test_esp32.py": "esp32emu tests: selftest, image formats, cycle model round trip, profiler, CPENABLE.",
    "src/emu.h": "Public structs & C API (CPU, SoC, displays, buzzers, LA, console, debugger).",
    "src/soc_internal.h": "Internal SoC backing arrays/helpers shared with components.",
    "src/cpu.c": "Xtensa LX106 interpreter, disassembler, breakpoints, PC profiler.",
    "src/soc.c": "Memory map, MMIO dispatch, event scheduler, reset/power-on only.",
    "src/rom.c": "ROM HLE routines (Cache_Read_*, _UserExceptionVector, Flash/UART helpers).",
    "src/crypto.c": "Minimal crypto stubs for SDK Wi-Fi/TLS.",
    "src/main.c": "CLI runner, stdin cmd loop, JSON events (disp/buzz/la/pins), SDL2 host loop.",
    "src/gui_sdl.c": "Native SDL2 GUI, audio mixer, 9-tab debugger, serial KB/mouse capture.",
    "src/chip_profile.c": "Chip variant definitions & defaults.",
    "src/chip_profile.h": "Chip profile struct/API.",
    "src/net.c": "Virtual Wi-Fi/net stack glue.",
    "src/net.h": "Virtual net stack API.",
    "src/net_profile.c": "Network profile loader.",
    "src/net_profile.h": "Network profile API.",
    "src/host_net.c": "libslirp host networking backend.",
    "src/host_net.h": "Host networking API.",
    "src/host_dns.c": "Local DNS responder for virtual network.",
    "src/host_dns.h": "Local DNS API.",
    "src/components/tft_spi.c": "MIPI DBI SPI TFT (ST7735/ST7789/ILI9341/ILI9488/GC9A01/ST7796): full GRAM, MADCTL MV/MX/MY, glass window, scroll/partial/idle/sleep, 12/16/18-bit, flip, backlight.",
    "src/components/tft_spi.h": "SPI TFT constants (TFT_MAX_W/H, TFT_CTRL_*, TFT_FLIP_*), bus hooks & GRAM helpers.",
    "tests/tft_spi.c": "SPI TFT full-GRAM tests: rotations/offsets, follow vs fixed window, RAMWRC, 12-bit, scroll, modes, flip, backlight.",
    "tests/tft_web.mjs": "Node check of the ESP32 web worker's TFT model against the same cases.",
    "src/components/ssd1306.c": "I2C/SPI/bit-bang SSD1306 OLED with 1/2/3/4-bit mixing.",
    "src/components/ssd1306.h": "SSD1306 component hooks.",
    "src/components/hspi.c": "SPI1 master (MOSI/MISO, DOUTDIN, dual/quad, SPI_FWRITE_DUAL, clock timing).",
    "src/components/hspi.h": "HSPI component hooks.",
    "src/components/spi0_flash.c": "SPI0 flash controller & spi_flash_* helpers.",
    "src/components/spi0_flash.h": "SPI0 flash controller API.",
    "src/components/spi_flash_chip.c": "SPI flash chip model (commands, status/QE/WEL, USR path).",
    "src/components/spi_flash_chip.h": "SPI flash chip API.",
    "src/components/uart.c": "UART0/1 timing, 128B FIFOs, loopback, errors, break, autobaud.",
    "src/components/uart.h": "UART component hooks.",
    "src/components/gpio.c": "GPIO, GPIO16, IO_MUX, sigma-delta, pin levels, soc_set_input.",
    "src/components/gpio.h": "GPIO component hooks.",
    "src/components/rtc.c": "RTC timer (absolute E.tick), deep sleep (0x708/0x744), wake.",
    "src/components/rtc.h": "RTC component hooks.",
    "src/components/timers.c": "FRC1/FRC2 hardware timers.",
    "src/components/timers.h": "Timer component hooks.",
    "src/components/watchdog.c": "Hardware WDT.",
    "src/components/watchdog.h": "Watchdog hooks.",
    "src/components/icache.c": "Flash instruction cache (DPORT 0x0C/0x24, miss ticks).",
    "src/components/icache.h": "icache hooks.",
    "src/components/i2s_slc.c": "I2S + SLC DMA (128-word FIFOs, descriptor chains, INUM_SLC).",
    "src/components/i2s_slc.h": "I2S/SLC hooks.",
    "src/components/dport_mac.c": "DPORT, eFuse, WDEV, MAC TX completion.",
    "src/components/dport_mac.h": "DPORT/MAC hooks.",
    "src/components/buzzer.c": "4-slot buzzer mixer.",
    "src/components/buzzer.h": "Buzzer hooks.",
    "src/components/logic_analyzer.c": "Logic analyzer ring buffer, divider, trigger, duration cap.",
    "src/components/logic_analyzer.h": "Logic analyzer hooks.",
    "src/components/png_writer.c": "Zero-dep PNG writer for TFT/OLED snapshots.",
    "gui/index.html": "Zero-build SPA web UI (ESP8266/ESP32 switch, TFT/OLED, Signals/LA, console).",
    "gui/wasm_worker.js": "Web worker for native ESP8266 WASM build.",
    "gui/esp32_worker.js": "ESM worker bridging Espressif esp-emu WASM co-sim (SSD1306/TFT/modules).",
    "gui/server.py": "Zero-dep Python stdlib HTTP/SSE server for native CLI.",
    "gui/flasher.html": "Web Serial ROM-SLIP flasher (synced from Minespclone).",
    "gui/lzma_enc.js": "LZMA1 encoder for the web flasher's xz mode (hash chains + rep matches, window 32 KiB).",
    "gui/xz_stub.js": "Generated: base64 of the ESP8266 xz flasher stub (tools/xzstub/embed.py).",
    "gui/relocate.js": "Moves bad-sector data to free sectors and re-points 0x402xxxxx pointers (flasher option, tools/relocate.mjs).",
    "tests/relocate_boot.mjs": "Boots the tft scroller with a destroyed rodata sector, original vs relocated frame.",
    "tools/xzstub/xzstub.c": "ESP8266 RAM stub: SLIP over UART, LZMA decode, sector-wise flash write with skip/block erase, CRC-32.",
    "tools/xzstub/lzma_dec.c": "Streaming LZMA1 decoder used by the stub (one symbol per call).",
    "tools/xzstub/host_test.c": "Host test for the decoder against `xz --format=lzma`.",
    "tools/xzstub/embed.py": "Writes gui/xz_stub.js from the stub build.",
    "tests/flasher_xz.mjs": "Page's flashSegmentXz() + JS encoder + stub running in the emulator, flash contents compared.",
    "tests/lzma_enc.mjs": "Checks stock xz decodes the JS LZMA encoder's output.",
    "tests/xzstub_emu.py": "Flashes real images through the xz stub in the emulator using xz-made streams.",
    "scripts/profile_esp32.py": "Native Espressif ESP32 backend profiling, parallel image runs, I2S WAV and trace.",
    "scripts/fetch_esp_emu.sh": "Fetches esp-emu WASM runtime & virtual modules into build/site/esp32.",
    "Makefile": "Native (make, make gui, make network), check, and WASM (make wasm) build.",
    ".github/workflows/wasm-pages.yml": "CI builds, smoke-tests, and deploys build/site (including pinned esp-emu).",
}

WHERE_TO_LOOK = [
    ("Classic ESP32 runner (LX6, cycle model, profiler)", "src/esp32/*.c, docs/ESP32.md, examples/esp32/, tests/test_esp32.py"),
    ("Memory map, MMIO dispatch, event order", "src/soc.c (peri_read/peri_write/soc_events), src/soc_internal.h"),
    ("Add a new peripheral", "src/components/<name>.{h,c} → add to COMPONENTS_SRC in Makefile → hook in src/soc.c → test in tests/"),
    ("SPI TFT (ST7735/ST7789/ILI9341/ILI9488/GC9A01/ST7796)", "src/components/tft_spi.{h,c}, gui/esp32_worker.js (st), gui/wasm_worker.js (case 'st7735'), tests/tft_spi.c, tests/tft_web.mjs"),
    ("SSD1306 OLED (I2C/SPI/mixing)", "src/components/ssd1306.{h,c}, gui/esp32_worker.js (ssd)"),
    ("HSPI / SPI_FWRITE_DUAL / MISO slave", "src/components/hspi.{h,c}"),
    ("Web UI TFT/OLED controls & dropdowns", "gui/index.html (#dispcard, TFT_VARIANTS, TFT_CTRL_RES, filterTftDropdowns)"),
    ("ESP32 co-sim & virtual modules", "gui/esp32_worker.js, scripts/fetch_esp_emu.sh"),
    ("Native ESP32 profiling & I2S captures", "scripts/profile_esp32.py, tests/test_profile_esp32.py"),
    ("Web UI ↔ native CLI protocol", "src/main.c (handle_command, emit_*) ↔ gui/server.py ↔ gui/index.html"),
    ("CLI flags (--tft-controller, --tft-offset/-gram/-flip/-bl, --st7735-*)", "src/main.c"),
    ("SDL2 debugger / 9-tab panel", "src/gui_sdl.c"),
    ("RTC / deep sleep / wake", "src/components/rtc.{h,c}, src/main.c (deep_sleep)"),
    ("Flash cache / SPI0 flash chip", "src/components/icache.{h,c}, src/components/spi0_flash.{h,c}, src/components/spi_flash_chip.{h,c}"),
    ("UART timing / FIFOs / loopback", "src/components/uart.{h,c}"),
    ("I2S / SLC DMA", "src/components/i2s_slc.{h,c}"),
    ("Logic Analyzer & Signals view", "src/components/logic_analyzer.{h,c}, gui/index.html"),
    ("ROM HLE / exception vectors", "src/rom.c"),
    ("Web Serial flasher", "gui/flasher.html"),
    ("Flasher xz mode (encoder, ESP8266 stub, tests)", "gui/lzma_enc.js, gui/xz_stub.js, tools/xzstub/, tests/flasher_xz.mjs"),
]


def collect_files():
    rels = set()
    for d in INDEX_DIRS:
        full = os.path.join(ROOT, d)
        if not os.path.isdir(full):
            continue
        for name in sorted(os.listdir(full)):
            p = os.path.join(full, name)
            if os.path.isfile(p) and os.path.splitext(name)[1] in INDEX_EXTS:
                rels.add(f"{d}/{name}")
    for ef in EXTRA_FILES:
        if os.path.isfile(os.path.join(ROOT, ef)):
            rels.add(ef)
    return sorted(rels)


def main():
    rels = collect_files()
    h = hashlib.sha256()
    rows = []
    for rel in rels:
        full = os.path.join(ROOT, rel)
        with open(full, "rb") as f:
            data = f.read()
        h.update(rel.encode("utf-8"))
        h.update(b"\0")
        h.update(data)
        lines = data.count(b"\n") + (1 if data and not data.endswith(b"\n") else 0)
        kb = len(data) / 1024.0
        purpose = PURPOSES.get(rel, "Test / example / support file.")
        rows.append((rel, lines, kb, purpose))

    fp = h.hexdigest()[:12]
    ts = datetime.now(timezone.utc).strftime("%Y-%m-%d %H:%M UTC")
    out = [
        "# Code Map (`docs/MAP.md`)",
        "",
        f"Generated {ts} by `tools/gen_code_map.py` (fingerprint `{fp}`). Read this first, then open only the target file or line range.",
        "",
        "## Architecture (1 paragraph)",
        "",
        "`src/cpu.c` (Xtensa LX106) and `src/rom.c` drive `src/soc.c` (memory map, MMIO dispatch, event scheduler, reset). Every peripheral lives in `src/components/*.c` with static state and `*_reset/*_read/*_write/*_due/*_event` hooks. `src/main.c` wraps it with CLI flags, JSON events, and either the native SDL2 GUI (`src/gui_sdl.c`) or stdin/stdout bridged by `gui/server.py` (local) / `gui/wasm_worker.js` (WASM). In the browser (`gui/index.html`), switching to ESP32/S3/C3/C6/P4 routes to `gui/esp32_worker.js` (Espressif `esp-emu` WASM co-sim with JS-emulated SSD1306 + SPI TFT and 10 virtual modules).",
        "",
        "## Where to look",
        "",
        "| Topic | File / Symbol |",
        "| --- | --- |",
    ]
    for topic, where in WHERE_TO_LOOK:
        out.append(f"| {topic} | {where} |")
    out.extend([
        "",
        "## Files",
        "",
        "| File | Lines | KB | Purpose |",
        "| --- | ---: | ---: | --- |",
    ])
    for rel, lines, kb, purpose in rows:
        out.append(f"| `{rel}` | {lines} | {kb:.1f} | {purpose} |")
    out.append("")

    with open(OUT, "w", encoding="utf-8") as f:
        f.write("\n".join(out))
    print(f"Wrote {OUT} ({len(rows)} files, fingerprint {fp})")


if __name__ == "__main__":
    main()
