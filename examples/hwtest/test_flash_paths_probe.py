#!/usr/bin/env python3
"""Run HWTEST22 on disposable emulator flash; never accesses real hardware.

Manual check, a few minutes per image: not part of `make check`."""
import argparse
import pathlib
import subprocess
import tempfile
from analyze_flash_paths_probe import parse, summarize

BASE, SIZE = 0x100000, 0x400000


def run(emu, src, out, uart, script=None, other=(), seconds=3):
    args = [str(emu), '--flash', str(src), '--flash-out', str(out), '--speed', '0', '--max-seconds', str(seconds),
            '--quiet', '--no-stdin', '--uart-log', str(uart)]
    if script:
        args += ['--script', str(script)]
    subprocess.run(args + list(other), check=True, timeout=900, capture_output=True)
    return uart.read_text(errors='replace')


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument('--emu', type=pathlib.Path, default=pathlib.Path('build/esp8266emu'))
    p.add_argument('--images', type=pathlib.Path, default=pathlib.Path('examples/hwtest/out-flash-paths'))
    p.add_argument('--mhz', type=int, choices=(80, 160), default=160)
    p.add_argument('--flash-latency', choices=('on', 'off'), default=None)
    args = p.parse_args()
    with tempfile.TemporaryDirectory(prefix='hwtest22-') as tmp:
        d = pathlib.Path(tmp)
        script = d / 'arm.txt'
        script.write_text('100 in 12 0\n200 in 12 -1\n')
        binary = (args.images / f'hwtest22-flash-paths-{args.mhz}mhz-40m.bin').read_bytes()
        initial = bytearray((i * 37 + 13) & 255 for i in range(SIZE))
        initial[:len(binary)] = binary
        src, out, uart = (d / n for n in ('flash.bin', 'out.bin', 'uart.txt'))
        src.write_bytes(initial)
        other = ('--ram-fill', '0xA5') + (('--flash-latency', args.flash_latency) if args.flash_latency else ())
        log = run(args.emu, src, out, uart, script, other=other, seconds=400)
        mhz, recs = parse(log)
        assert mhz == args.mhz
        expected = bytearray(initial)
        expected[BASE:BASE + 0x100000] = b'\xff' * 0x100000
        assert out.read_bytes() == expected, 'flash differs from expected data or outside-range canaries'
        print('PASS: 248 records, blank final range, canaries intact')
        print(summarize(mhz, recs))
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
