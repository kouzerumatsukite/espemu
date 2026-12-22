#!/usr/bin/env python3
"""Run hwtest18 against disposable emulated flash; never accesses a real board."""
import argparse
import csv
import pathlib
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
    args = p.parse_args()
    with tempfile.TemporaryDirectory(prefix='hwtest18-') as tmp:
        d = pathlib.Path(tmp)
        script = d / 'arm.txt'
        script.write_text('100 in 12 0\n200 in 12 -1\n')
        for freq in ('40m', '80m'):
            binary = (args.images / f'hwtest18-{args.mhz}mhz-{freq}.bin').read_bytes()
            src = d / f'{freq}.bin'
            image = bytearray((i * 37 + 13) & 255 for i in range(FLASH_SIZE))
            image[:len(binary)] = binary
            src.write_bytes(image)
            out, uart, pins = d / f'{freq}-out.bin', d / f'{freq}.uart', d / f'{freq}.csv'
            log = run(args.emu, src, out, uart, script, pins)
            assert 'PASS: verified every byte' in log, log
            assert 'ERASE count=256' in log and 'PROGRAM count=4096' in log and 'READ_VERIFY count=4096' in log
            data = out.read_bytes()
            assert len(data) == FLASH_SIZE
            assert data[:OTA_BEGIN] == image[:OTA_BEGIN] and data[OTA_END:] == image[OTA_END:]
            for addr in range(OTA_BEGIN, OTA_END, 4):
                want = 0xa5a55a5a ^ (((addr >> 2) * 0x9e3779b9) & 0xffffffff)
                assert struct.unpack_from('<I', data, addr)[0] == want, hex(addr)
            assert pulse_groups(pins) == [[1, 256], [0, 4096], [1, 4096]]
            print(freq, 'PASS: exact OTA bytes, canaries unaffected, marker counts')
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
