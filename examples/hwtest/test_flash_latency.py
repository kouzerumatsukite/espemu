#!/usr/bin/env python3
"""Run hwtest18 against disposable emulated flash; never accesses a real board."""
import argparse
import csv
import pathlib
import re
import struct
import subprocess
import tempfile

HERE = pathlib.Path(__file__).resolve().parent
OTA_BEGIN, OTA_END, FLASH_SIZE = 0x100000, 0x200000, 0x400000


def run(emu, src, out, uart, script=None, pins=None, other=(), seconds=3):
    args = [str(emu), '--flash', str(src), '--flash-out', str(out), '--speed', '0',
            '--max-seconds', str(seconds), '--quiet', '--no-stdin', '--uart-log', str(uart)]
    if script:
        args += ['--script', str(script)]
    if pins:
        args += ['--gpio-csv', str(pins), '--gpio-pins', '4,5']
    subprocess.run(args + list(other), check=True, timeout=60, capture_output=True)
    return uart.read_text(errors='replace')


def pulse_groups(pins):
    groups = []
    with pins.open() as f:
        for row in csv.DictReader(f):
            pin, level = int(row['pin']), int(row['level'])
            if pin == 5:
                groups.append([level, 0])
            elif pin == 4 and level:
                groups[-1][1] += 1
    return [x for x in groups if x[1]]


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument('--emu', type=pathlib.Path, default=HERE.parents[1] / 'build/esp8266emu')
    p.add_argument('--images', type=pathlib.Path, default=HERE / 'out-flash-latency')
    p.add_argument('--mhz', type=int, default=160)
    p.add_argument('--baseline', action='store_true', help='test original address-dependent pattern')
    p.add_argument('--flash-latency', choices=('off', 'on'), default=None,
                   help='omit to test the emulator default')
    args = p.parse_args()
    name = 'hwtest18' if args.baseline else 'hwtest18-patterns'
    with tempfile.TemporaryDirectory(prefix='hwtest18-') as tmp:
        d = pathlib.Path(tmp)
        script = d / 'arm.txt'
        script.write_text('100 in 12 0\n200 in 12 -1\n')
        for freq in ('40m', '80m'):
            binary = (args.images / f'{name}-{args.mhz}mhz-{freq}.bin').read_bytes()
            src = d / f'{freq}.bin'
            image = bytearray((i * 37 + 13) & 255 for i in range(FLASH_SIZE))
            image[:len(binary)] = binary
            src.write_bytes(image)
            out, uart, pins = d / f'{freq}-out.bin', d / f'{freq}.uart', d / f'{freq}.csv'
            seconds = 24 if args.flash_latency != 'off' else 3
            options = ('--flash-latency', args.flash_latency) if args.flash_latency else ()
            log = run(args.emu, src, out, uart, script, pins, other=options, seconds=seconds)
            assert 'PASS: verified every byte' in log, log
            assert 'ERASE count=256' in log and 'PROGRAM count=4096' in log and 'READ_VERIFY count=4096' in log
            data = out.read_bytes()
            assert len(data) == FLASH_SIZE
            assert data[:OTA_BEGIN] == image[:OTA_BEGIN] and data[OTA_END:] == image[OTA_END:]
            for addr in range(OTA_BEGIN, OTA_END, 4):
                if args.baseline:
                    want = 0xa5a55a5a ^ (((addr >> 2) * 0x9e3779b9) & 0xffffffff)
                else:
                    offset = addr - OTA_BEGIN
                    want = (0xffffffff, 0xfefefefe, 0xaaaaaaaa, 0)[(offset // 256 + offset // 4096) % 4]
                assert struct.unpack_from('<I', data, addr)[0] == want, hex(addr)
            if not args.baseline:
                for pattern in ('FF', 'FE', 'AA', '00'):
                    assert f'PROGRAM_{pattern} count=1024' in log, log
                # Rotating sector order gives each pattern equal counts and equal page offsets.
                for offset in range(16):
                    counts = {v: 0 for v in (0xff, 0xfe, 0xaa, 0x00)}
                    for sector in range(256):
                        counts[data[OTA_BEGIN + sector * 4096 + offset * 256]] += 1
                    assert set(counts.values()) == {64}, counts
            assert pulse_groups(pins) == [[1, 256], [0, 4096], [1, 4096]]
            if args.flash_latency != 'off':
                targets_ns = {'PROGRAM_FF': 328110, 'PROGRAM_FE': 594490,
                              'PROGRAM_AA': 595690, 'PROGRAM_00': 598100,
                              'READ_VERIFY': 78320}
                for label, target_ns in targets_ns.items():
                    match = re.search(r'^' + label + r' count=\d+ min_cycles=\d+ mean_cycles=(\d+)', log, re.M)
                    assert match, (label, log)
                    # GPIO marker and CCOUNT instructions add a few cycles around the ROM call.
                    expected = target_ns * args.mhz / 1000
                    assert abs(int(match.group(1)) - expected) <= 128, (label, match.group(1), expected)
                # Erase time follows the programmed-page model (22-60 ms for 256 full sectors; see the manual).
                match = re.search(r'^ERASE count=\d+ min_cycles=\d+ mean_cycles=(\d+)', log, re.M)
                assert match and 22000 * args.mhz <= int(match.group(1)) <= 60000 * args.mhz, log
            print(freq, 'PASS: exact OTA bytes, canaries unaffected, marker counts')
            for line in log.splitlines():
                if line.startswith(('ERASE ', 'PROGRAM_FF ', 'PROGRAM_FE ',
                                    'PROGRAM_AA ', 'PROGRAM_00 ', 'READ_VERIFY ')):
                    print(' ', line)
        # Use 4 MiB image with a deliberately wrong density ID, or don't arm.
        for name, other, arm, expected in (
            ('no-arm', (), None, 'Arm: momentarily'),
            ('wrong-id', ('--flash-id', '0x1540ef'), script, 'FAIL requires JEDEC 4 MiB flash'),
        ):
            out, uart = d / f'{name}.bin', d / f'{name}.uart'
            log = run(args.emu, src, out, uart, arm, other=other, seconds=0.5)
            assert expected in log and not out.exists(), log
            print(name, 'PASS: no flash mutation')


if __name__ == '__main__':
    main()
