#!/usr/bin/env bash
# Builds smptest.elf and smptest.bin (RAM-only image, usable as the ROM's second-stage "bootloader" in QEMU).
set -euo pipefail
cd "$(dirname "$0")"
CC="${XTENSA32_CC:-xtensa-esp32-elf-gcc}"
"$CC" -O1 -mlongcalls -nostdlib -Wl,--no-warn-rwx-segments -T link.ld ${DEFS:-} smptest.c -o smptest.elf -lgcc
python3 -I ../../../tools/esp32_elf2image.py smptest.elf smptest.bin
