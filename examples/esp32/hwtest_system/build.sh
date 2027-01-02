#!/usr/bin/env bash
# Builds hwtest_system.elf / hwtest_system.bin with an ESP32 Xtensa toolchain (xtensa-esp32-elf-gcc on PATH).
set -euo pipefail
cd "$(dirname "$0")"
CC="${XTENSA32_CC:-xtensa-esp32-elf-gcc}"
"$CC" ${BOARD_ONLY:+-DBOARD_ONLY_REGIONS} -O2 -mlongcalls -mtext-section-literals -nostdlib -Wall -Wextra -Wno-unused-parameter -Wl,--no-warn-rwx-segments -T link.ld hwtest_system.c hwtest_periph.c hwtest_wired.c hwtest_extra.c vectors.S -o hwtest_system.elf -lgcc
python3 -I ../../../tools/esp32_elf2image.py hwtest_system.elf hwtest_system.bin
