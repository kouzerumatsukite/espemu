# xz flasher stub for the ESP8266

A small RAM stub (3.8 KB of code, about 59 KB of buffers) that the web flasher (`gui/flasher.html`) loads through the ROM
bootloader in place of esptool's stub. It takes an **LZMA stream** (the format `xz --format=lzma` writes, the same codec
as `.xz`) instead of zlib, decodes it on the chip and programs the flash sector by sector.

| file | what |
| --- | --- |
| `xzstub.c` | stub: SLIP framing, UART RX interrupt + ring buffer, commands, flash writing |
| `lzma_dec.c/.h` | streaming LZMA1 decoder (lc 0..3, lp 0, pb 0..2, 32 KiB window); one symbol per call |
| `xzstub.ld`, `Makefile` | link script (code in IRAM, buffers in DRAM like esptool's stub) and build |
| `embed.py` | writes `gui/xz_stub.js` (base64 of the build) |
| `host_test.c` | runs the decoder on the host against `xz` output |
| `../../gui/lzma_enc.js` | the browser-side encoder |

Build: `sudo apt-get install gcc-xtensa-lx106 binutils-xtensa-lx106`, then `make -C tools/xzstub && python3 tools/xzstub/embed.py`.
Commit the regenerated `gui/xz_stub.js`.

## Protocol

Same SLIP framing and request/response layout as the ROM loader (`dir, cmd, size, checksum, data`; reply
`dir=1, cmd, size=2, val, status, error`). Supported: `CHANGE_BAUD 0x0F`, `READ_REG 0x0A`, `SPI_SET_PARAMS 0x0B`,
`FLASH_END 0x04` and

* `0xD8 XZ_BEGIN`: `u32 flash_offset (4 KiB aligned), u32 output_size, u32 stream_size, u32 props | dict_bits << 8`
* `0xD9 XZ_DATA`: `u32 seq` + up to 1024 stream bytes; the checksum field is the usual XOR (seed 0xEF) of the stream bytes.
  The stub acknowledges as soon as the block is stored and decodes while the next block arrives.
* `0xDA XZ_END`: the reply's `val` is the CRC-32 of everything written; the page compares it with its own.

Error codes (reply byte after the 0 status): `0x05` unknown command, `0x07` checksum, `0x09` flash erase/write failed,
`0x20` bad parameter, `0x21` corrupt stream, `0x22` block out of order, `0x23` wrong state, `0x24` UART overflow (a byte was
lost), `0x25` truncated stream.

## What it does to the flash

For every 4 KiB output sector the stub reads the current contents first.
* identical: nothing is written (re-flashing an unchanged bootloader/SDK data costs a read);
* only bits need clearing: programmed without an erase;
* otherwise erased, using one 64 KiB block erase when the sector starts an aligned block that will be fully overwritten
  (about 3x faster than sixteen sector erases), and a sector erase for the rest;
* all-0xFF pages are never programmed.

## Tests

* `make -C tools/xzstub host-test`, then `build/host_test file.lzma out.bin 77` (needs a `.lzma` with a known size).
* `python3 tests/xzstub_emu.py FILES...` boots the stub in the emulator and flashes through its UART.
* `node tests/flasher_xz.mjs` runs the page's own `flashSegmentXz()` and the JS encoder against the stub in the emulator.
* `node tests/lzma_enc.mjs` checks that stock `xz` decodes the JS encoder's output.

The emulator's ROM flash calls advance time without letting the CPU take interrupts, so UART bytes arriving during a
timed erase overflow its 128 byte FIFO; the emulator tests therefore run with `--flash-latency off`. On the chip the ROM
calls leave interrupts enabled (esptool's own stub relies on that) and the 4 KiB ring buffer absorbs a full erase.
