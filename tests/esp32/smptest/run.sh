#!/usr/bin/env bash
# Runs smptest on esp32emu; with QEMU_XTENSA set also on QEMU's two-core esp32 machine, and compares.
set -euo pipefail
cd "$(dirname "$0")"
./build.sh >/dev/null
(../../../build/esp32emu -q --ms "${EMU_MS:-3000}" smptest.elf 2>&1 || true) | tr -d '\r' | grep '^SMP' > /tmp/smptest.emu || true
cat /tmp/smptest.emu
if [ -n "${QEMU_XTENSA:-}" ]; then
  python3 - <<'PY'
d = open('smptest.bin', 'rb').read()
f = bytearray(b'\xff' * 0x400000); f[0x1000:0x1000 + len(d)] = d
open('/tmp/smptest.flash', 'wb').write(f)
PY
  rm -f /tmp/smptest.ser
  timeout "${QEMU_SECS:-20}" "$QEMU_XTENSA" -nographic -machine esp32 -drive file=/tmp/smptest.flash,if=mtd,format=raw -serial file:/tmp/smptest.ser -monitor none </dev/null >/dev/null 2>&1 || true
  tr -d '\r' < /tmp/smptest.ser | grep '^SMP' > /tmp/smptest.ref || true
  diff /tmp/smptest.ref /tmp/smptest.emu && echo "smptest: identical to QEMU"
fi
