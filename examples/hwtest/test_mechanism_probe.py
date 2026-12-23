#!/usr/bin/env python3
"""Run HWTEST21 on disposable emulator flash; never accesses real hardware.

Manual check, several minutes per image: not part of `make check`."""
import argparse
import pathlib
import tempfile
from analyze_mechanism_probe import parse, summarize
import subprocess


def run(emu, src, out, uart, script=None, other=(), seconds=3):
    args = [str(emu), '--flash', str(src), '--flash-out', str(out), '--speed', '0', '--max-seconds', str(seconds),
            '--quiet', '--no-stdin', '--uart-log', str(uart)]
    if script:
        args += ['--script', str(script)]
    subprocess.run(args + list(other), check=True, timeout=900, capture_output=True)
    return uart.read_text(errors='replace')

BASE, SIZE = 0x100000, 0x400000


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument('--emu', type=pathlib.Path, default=pathlib.Path('build/esp8266emu'))
    p.add_argument('--images', type=pathlib.Path, default=pathlib.Path('examples/hwtest/out-erase-mechanism'))
    p.add_argument('--mhz', type=int, choices=(80, 160), default=160)
    p.add_argument('--flash-latency', default=None)
    args = p.parse_args()
    with tempfile.TemporaryDirectory(prefix='hwtest21-') as tmp:
        d = pathlib.Path(tmp)
        script = d / 'arm.txt'
        script.write_text('100 in 12 0\n200 in 12 -1\n')
        for freq in ('40m', '80m'):
            binary = (args.images / f'hwtest21-erase-mechanism-{args.mhz}mhz-{freq}.bin').read_bytes()
            initial = bytearray((i * 37 + 13) & 255 for i in range(SIZE))
            initial[:len(binary)] = binary
            src, out, uart = (d / n for n in ('flash.bin', 'out.bin', 'uart.txt'))
            src.write_bytes(initial)
            other = ('--ram-fill', '0xA5') + (('--flash-latency', args.flash_latency) if args.flash_latency else ())
            log = run(args.emu, src, out, uart, script, other=other, seconds=400)
            mhz, items = parse(log)
            assert mhz == args.mhz
            actual = out.read_bytes()
            expected = bytearray(initial)
            expected[BASE:BASE + 0x100000] = b'\xff' * 0x100000  # every phase ends with an erase
            assert actual == expected, 'flash differs from expected data or outside-range canaries'
            print(freq, 'PASS: 3576 erase records, blank final range, canaries intact')
        print(summarize(mhz, items))
        for name, other, arm, want in (
            ('no-arm', (), None, 'Arm: momentarily'),
            ('wrong-id', ('--flash-id', '0x1540ef'), script, 'FAIL requires JEDEC 4 MiB flash'),
        ):
            out.unlink(missing_ok=True)
            log = run(args.emu, src, out, uart, arm, other=other, seconds=0.5)
            assert want in log and not out.exists(), name
            print(name, 'PASS: no flash mutation')


if __name__ == '__main__':
    main()
