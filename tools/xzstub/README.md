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

* `0xD8 XZ_BEGIN`: `u32 flash_offset (4 KiB aligned), u32 output_size, u32 stream_size, u32 props | dict_bits << 8`, optional `u32 flags` (bit 0: keep going past bad sectors)
* `0xD9 XZ_DATA`: `u32 seq` + up to 1024 stream bytes; the checksum field is the usual XOR (seed 0xEF) of the stream bytes.
  The stub acknowledges as soon as the block is stored and decodes while the next block arrives.
* `0xDA XZ_END`: the reply's `val` is the CRC-32 of the data (including sectors that were skipped); the page compares it with its own.
* `0xDB XZ_BADLIST`: reply data = `u32 count` + that many sector addresses that could not be written.
* `0xDC XZ_SKIP`: list of `u32` sector addresses (up to 32) the stub must never touch; their data is dropped.

Error codes (reply byte after the 0 status): `0x05` unknown command, `0x07` checksum, `0x09` flash erase/write failed,
`0x20` bad parameter, `0x21` corrupt stream, `0x22` block out of order, `0x23` wrong state, `0x24` UART overflow (a byte was
lost), `0x25` truncated stream, `0x26` more than 16 bad sectors.

## What it does to the flash

For every 4 KiB output sector the stub reads the current contents first.
* identical: nothing is written (re-flashing an unchanged bootloader/SDK data costs a read);
* only bits need clearing: programmed without an erase;
* otherwise erased, using one 64 KiB block erase when the sector starts an aligned block that will be fully overwritten
  (about 3x faster than sixteen sector erases), and a sector erase for the rest;
* all-0xFF pages are never programmed.

## Bad sectors

Erase and program are issued directly on SPI0 (as pvvx's SpiFlash.c does) rather than through the ROM calls, because the ROM
polls the status register forever when a sector never finishes. Every wait has a timeout (sector erase 1.5 s, block erase 4 s,
page program 50 ms; the datasheet maxima are 0.4 s, 2 s, 3 ms), and each written sector is read back and compared.
With the flag set (page: **Skip bad sectors**, on by default) a sector that times out, ignores the commands or does not hold the
data is recorded and the flash goes on; a failed 64 KiB block erase is retried sector by sector to find the bad one. After 16
bad sectors it gives up (0x26). Without the flag the first failure is reported as an error (0x09) instead of hanging.
`XZ_SKIP` implements the "avoid these sectors" field. Test faults: `esp8266emu --flash-bad-sector ADDR[:ignore|:stuck]`.

## Tests

* `make -C tools/xzstub host-test`, then `build/host_test file.lzma out.bin 77` (needs a `.lzma` with a known size).
* `python3 tests/xzstub_emu.py FILES...` boots the stub in the emulator and flashes through its UART.
* `node tests/flasher_xz.mjs` runs the page's own `flashSegmentXz()` and the JS encoder against the stub in the emulator.
* `node tests/lzma_enc.mjs` checks that stock `xz` decodes the JS encoder's output.

The emulator's ROM flash calls advance time without letting the CPU take interrupts, so UART bytes arriving during a
timed erase overflow its 128 byte FIFO; the emulator tests therefore run with `--flash-latency off`. On the chip the ROM
calls leave interrupts enabled (esptool's own stub relies on that) and the 4 KiB ring buffer absorbs a full erase.
