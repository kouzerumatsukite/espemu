#!/usr/bin/env bash
# Build one-shot hwtest18 binaries at DIO 40/80 MHz, for the 4 MiB NoSDK layout.
set -euo pipefail
cd "$(dirname "$0")"
MHZ="${MHZ:-160}"
PATTERNS="${PATTERNS:-1}"
case "$PATTERNS" in
  1) NAME=hwtest18-patterns ;;
  0) NAME=hwtest18 ;;
  *) echo "PATTERNS must be 0 or 1" >&2; exit 2 ;;
esac
OUT="${OUT:-$PWD/out-flash-latency}"
mkdir -p "$OUT"
CC="${CC:-xtensa-lx106-elf-gcc}"
cat > "$OUT/flash_latency_rom.ld" <<'LD'
PROVIDE ( rom_i2c_writeReg = 0x400072d8 );
PROVIDE ( Cache_Read_Disable = 0x400047f0 );
PROVIDE ( SPIRead = 0x40004b1c );
PROVIDE ( SPIWrite = 0x40004a4c );
PROVIDE ( SPIEraseSector = 0x40004a00 );
LD
"$CC" -Os -mlongcalls -mtext-section-literals -ffreestanding -fno-builtin -nostdlib -Wall -Wextra \
  -DMHZ="$MHZ" -DPATTERNS="$PATTERNS" -Wl,--gc-sections -T "$OUT/flash_latency_rom.ld" -T hwtest.ld \
  flash_latency.c -lgcc -o "$OUT/${NAME}-${MHZ}mhz.elf"
for freq in 40m 80m; do
  stem="$OUT/${NAME}-${MHZ}mhz-${freq}"
  python3 -m esptool --chip esp8266 elf2image --flash_mode dio --flash_freq "$freq" --flash_size 4MB \
    -o "$stem-" "$OUT/${NAME}-${MHZ}mhz.elf"
  # No IROM code: the image must be confined to the initial program region.
  test ! -s "$stem-0x10000.bin"
  mv "$stem-0x00000.bin" "$stem.bin"
  python3 - "$stem.bin" <<'PY'
from pathlib import Path
import sys
p = Path(sys.argv[1])
data = p.read_bytes()
assert data[0] == 0xe9 and len(data) < 0x100000, 'unexpected image layout'
print(p.name, len(data), 'bytes')
PY
done
