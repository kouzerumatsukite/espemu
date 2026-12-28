#!/usr/bin/env bash
# Builds selftest.elf / selftest.bin with an ESP32 Xtensa toolchain (xtensa-esp32-elf-gcc on PATH).
set -euo pipefail
cd "$(dirname "$0")"
CC="${XTENSA32_CC:-xtensa-esp32-elf-gcc}"
"$CC" -O2 -mlongcalls -mtext-section-literals -nostdlib -Wl,--no-warn-rwx-segments -T link.ld selftest.c asm.S -o selftest.elf -lm -lgcc
python3 -I ../../../tools/esp32_elf2image.py selftest.elf selftest.bin
