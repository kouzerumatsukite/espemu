#!/usr/bin/env python3
"""Minimal ESP32 (classic) app image writer: ELF -> .bin for write_flash 0x10000.

Writes the layout the ESP-IDF second-stage bootloader loads: 8-byte header (0xE9), 16-byte
extended header (chip id 0, hash not appended), segments, checksum. Flash-mapped segments
(DROM 0x3F400000.., IROM 0x400C2000..) are placed so their address and flash offset agree modulo
64 KiB, with padding segments in between, as esptool's elf2image does. Standard library only.

usage: esp32_elf2image.py IN.elf OUT.bin [--flash-mode dio] [--flash-freq 40m] [--flash-size 4MB]
"""
import struct
import sys

MODES = {'qio': 0, 'qout': 1, 'dio': 2, 'dout': 3}
FREQS = {'40m': 0, '26m': 1, '20m': 2, '80m': 0xF}
SIZES = {'1MB': 0, '2MB': 1, '4MB': 2, '8MB': 3, '16MB': 4}
APP_OFFSET = 0x10000


def is_flash(a):
    return 0x3F400000 <= a < 0x3F800000 or 0x400C2000 <= a < 0x40C00000


def read_segments(data):
    if data[:4] != b'\x7fELF' or data[4] != 1 or data[5] != 1:
        sys.exit('not a 32-bit little-endian ELF')
    entry, phoff = struct.unpack_from('<II', data, 24)
    phentsize, phnum = struct.unpack_from('<HH', data, 42)
    segs = []
    for i in range(phnum):
        p_type, p_off, p_vaddr, _, p_filesz = struct.unpack_from('<IIIII', data, phoff + i * phentsize)
        if p_type == 1 and p_filesz:
            segs.append((p_vaddr, data[p_off:p_off + p_filesz]))
    return entry, segs


def main(argv):
    args, opts = [], {'--flash-mode': 'dio', '--flash-freq': '40m', '--flash-size': '4MB'}
    it = iter(argv)
    for a in it:
        if a in opts:
            opts[a] = next(it)
        else:
            args.append(a)
    if len(args) != 2:
        sys.exit(__doc__)
    entry, segs = read_segments(open(args[0], 'rb').read())
    flash = sorted([s for s in segs if is_flash(s[0])])
    ram = [s for s in segs if not is_flash(s[0])]
    out = bytearray()
    out += struct.pack('<BBBBI', 0xE9, 0, MODES[opts['--flash-mode']],
                       (SIZES[opts['--flash-size']] << 4) | FREQS[opts['--flash-freq']], entry)
    # wp_pin, spi_pin_drv x3, chip_id, min_chip_rev, min_chip_rev_full, max_chip_rev_full, reserved x4, hash_appended
    out += struct.pack('<B3BHBHH4BB', 0xEE, 0, 0, 0, 0, 0, 0, 0xFFFF, 0, 0, 0, 0, 0)
    nseg = 0
    checksum = 0xEF

    def put(addr, payload):
        nonlocal nseg, checksum
        payload = bytes(payload) + b'\0' * (-len(payload) % 4)
        out.extend(struct.pack('<II', addr, len(payload)))
        out.extend(payload)
        for b in payload:
            checksum ^= b
        nseg += 1

    pending_ram = list(ram)
    for addr, payload in flash:
        # The payload starts at flash offset APP_OFFSET + len(out) + 8; it must equal addr modulo 64 KiB.
        while True:
            here = APP_OFFSET + len(out) + 8
            gap = (addr - here) % 0x10000
            if gap == 0:
                break
            if pending_ram and len(pending_ram[0][1]) + 8 <= gap - 8:
                put(*pending_ram.pop(0))           # fill the gap with RAM segments when they fit
                continue
            if gap < 8:
                gap += 0x10000
            put(0, b'\0' * (gap - 8))              # padding segment (load address 0: not loaded)
        put(addr, payload)
    for s in pending_ram:
        put(*s)
    out[1] = nseg
    out += b'\0' * (15 - len(out) % 16)
    out.append(checksum)
    open(args[1], 'wb').write(out)
    print('%s: %d segments, %d bytes, entry 0x%08x' % (args[1], nseg, len(out), entry))


if __name__ == '__main__':
    main(sys.argv[1:])
