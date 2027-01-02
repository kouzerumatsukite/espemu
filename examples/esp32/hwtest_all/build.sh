#!/usr/bin/env bash
# Builds the one-firmware ESP32 board test: HWTEST23 (hwtest_cycles) + HWTEST24 (hwtest_system) in one image,
# hwtest_all.elf / hwtest_all.bin, with an ESP32 Xtensa toolchain (xtensa-esp32-elf-gcc on PATH).
set -euo pipefail
cd "$(dirname "$0")"
CC="${XTENSA32_CC:-xtensa-esp32-elf-gcc}"
C=../hwtest_cycles; S=../hwtest_system
OBJ="$(mktemp -d)"; trap 'rm -rf "$OBJ"' EXIT
CF="-DHWT_COMBINED -O2 -mlongcalls -mtext-section-literals -Wall -Wextra -Wno-unused-parameter"
# hwtest_cycles.c keeps its own pass/set_240mhz/cpu_mhz; renamed so hwtest_system.c can call them
"$CC" $CF -Dpass=hwt23_pass -Dset_240mhz=hwt23_set_240mhz -Dcpu_mhz=hwt23_cpu_mhz -c $C/hwtest_cycles.c -o "$OBJ/c.o"
"$CC" $CF ${BOARD_ONLY:+-DBOARD_ONLY_REGIONS} -c $S/hwtest_system.c -o "$OBJ/s.o"
"$CC" $CF -c $C/bench.S -o "$OBJ/b.o"
"$CC" $CF -c $S/hwtest_periph.c -o "$OBJ/p.o"
"$CC" $CF -c $S/hwtest_wired.c -o "$OBJ/w.o"
"$CC" $CF -c $S/hwtest_extra.c -o "$OBJ/x.o"
"$CC" $CF -c $S/hwtest_clocks.c -o "$OBJ/k.o"
"$CC" $CF -c $S/vectors.S -o "$OBJ/v.o"
"$CC" -nostdlib -Wl,--no-warn-rwx-segments -T $S/link.ld "$OBJ"/*.o -o hwtest_all.elf -lgcc
python3 -I ../../../tools/esp32_elf2image.py hwtest_all.elf hwtest_all.bin
