#!/usr/bin/env bash
# Builds hwtest_cycles.elf / hwtest_cycles.bin with an ESP32 Xtensa toolchain (xtensa-esp32-elf-gcc on PATH).
set -euo pipefail
cd "$(dirname "$0")"
CC="${XTENSA32_CC:-xtensa-esp32-elf-gcc}"
"$CC" -O2 -mlongcalls -mtext-section-literals -nostdlib -Wl,--no-warn-rwx-segments -T link.ld hwtest_cycles.c bench.S -o hwtest_cycles.elf -lgcc
python3 -I ../../../tools/esp32_elf2image.py hwtest_cycles.elf hwtest_cycles.bin
