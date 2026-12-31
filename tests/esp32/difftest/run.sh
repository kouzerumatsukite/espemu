#!/usr/bin/env bash
# Runs difftest on esp32emu and (if QEMU_XTENSA points at Espressif's qemu-system-xtensa) on QEMU's esp32 machine and diffs the output.
# usage: run.sh [DEFS]   e.g. run.sh "-DVERBOSE"      Without QEMU only esp32emu runs, compared with difftest.golden.
set -euo pipefail
cd "$(dirname "$0")"
DEFS="${1:-}" ./build.sh >/dev/null
emu=../../../build/esp32emu
($emu -q --ms ${EMU_MS:-60000} difftest.elf 2>&1 || true) | tr -d '\r' | grep '^D[TV]' > /tmp/difftest.emu || true
if [ -n "${QEMU_XTENSA:-}" ]; then
  python3 - <<'PY'
d = open('difftest.bin', 'rb').read()
f = bytearray(b'\xff' * 0x400000); f[0x1000:0x1000 + len(d)] = d
open('/tmp/difftest.flash', 'wb').write(f)
PY
  rm -f /tmp/difftest.ser
  timeout "${QEMU_SECS:-20}" "$QEMU_XTENSA" -nographic -machine esp32 -drive file=/tmp/difftest.flash,if=mtd,format=raw -serial file:/tmp/difftest.ser -monitor none </dev/null >/dev/null 2>&1 || true
  tr -d '\r' < /tmp/difftest.ser | grep '^D[TV]' > /tmp/difftest.ref
  ref=/tmp/difftest.ref
else
  ref=difftest.golden
fi
if diff "$ref" /tmp/difftest.emu > /tmp/difftest.diff; then echo "difftest: identical ($(wc -l < /tmp/difftest.emu) lines)"; else echo "difftest: DIFFERENCES"; head -${DIFFLINES:-20} /tmp/difftest.diff; exit 1; fi
