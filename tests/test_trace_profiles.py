"""Native ESP8266 CPU/storage traces are opt-in and preserve guest behavior."""
import csv
import functools
import json
import os
from pathlib import Path
import struct
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
EXE = ROOT / 'build/esp8266emu'


def idle_image():
    code = bytes.fromhex('06ffff00')
    body = struct.pack('<BBBBIII', 0xe9, 1, 0, 0x20,
                       0x40100000, 0x40100000, len(code)) + code
    return body + bytes((-len(body)-1) % 16) + bytes([functools.reduce(int.__xor__, code, 0xef)])


def mapped_image():
    """Enable cache from IRAM, jump to mapped IROM, read one data cache line."""
    base = 0x40100000
    code = bytearray(struct.pack('<II', 0x40004678, 0x40201000))

    def emit(value, size=3):
        code.extend(value.to_bytes(size, 'little'))

    def l32r(register, address):
        pc = base + len(code)
        offset = (address - ((pc + 3) & ~3)) // 4
        emit(((offset & 65535) << 8) | (register << 4) | 1)

    for register in (2, 3, 4):       # movi.n a2/a3/a4, 0
        emit((register << 8) | 0x0c, 2)
    l32r(5, base)
    emit(0x0005c0)                  # callx0 a5: Cache_Read_Enable
    l32r(5, base + 4)
    emit(0x0005a0)                  # jx a5: mapped program
    code.extend(bytes((-len(code)) % 4))
    body = struct.pack('<BBBBIII', 0xe9, 1, 0, 0x20,
                       base+8, base, len(code)) + code
    body += bytes((-len(body)-1) % 16) + bytes([functools.reduce(int.__xor__, code, 0xef)])
    image = bytearray(b'\xff' * 0x2000)
    image[:len(body)] = body
    image[0xfc0:0xfc4] = b'\x12\x34\x56\x78'
    image[0x1000:0x1006] = bytes.fromhex('21f0ff06ffff')  # l32r a2, 0x40200fc0; j to self
    return image


def powercut_image():
    raw = bytes.fromhex(' '.join(line for line in
        (ROOT/'tests/powercut_fixture.hex').read_text().splitlines()
        if not line.startswith('#')))
    image = bytearray(b'\xff' * 0x8000)
    image[:len(raw)] = raw
    image[0x7000:0x8000] = bytes(0x1000)
    return image


def rows(path):
    return list(csv.DictReader(line for line in path.read_text().splitlines()
                                if not line.startswith('#')))


class NativeTraceTests(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.addCleanup(self.temp.cleanup)
        self.path = Path(self.temp.name)
        self.environment = {k: v for k, v in os.environ.items()
                            if not k.startswith(('HOT_', 'STORAGE_'))}

    def run_image(self, image, extra=None, check=True):
        p = self.path
        (p/'flash.bin').write_bytes(image)
        result = subprocess.run([str(EXE), '--flash', str(p/'flash.bin'),
                                '--max-seconds', '0.1', '--speed', '0',
                                '--quiet', '--no-stdin',
                                '--report', str(p/'report.json'),
                                '--uart-log', str(p/'uart.bin')],
                                capture_output=True, check=check, timeout=20,
                                env=self.environment | (extra or {}))
        if check:
            return json.loads((p/'report.json').read_text()), (p/'uart.bin').read_bytes()
        return result

    def test_windows_exact_and_guest_neutral(self):
        baseline = self.run_image(idle_image())
        self.assertTrue(baseline[1])
        hot = self.path/'hot.csv'
        profiled = self.run_image(idle_image(), {'HOT_PROFILE': str(hot),
                                                 'HOT_WINDOWS_MS': '10:40,50:80'})
        self.assertEqual(baseline, profiled)
        entries = rows(hot)
        self.assertEqual({r['pc'] for r in entries}, {'40100000'})
        for window in ('0', '1'):
            entries_w = [r for r in entries if r['window'] == window]
            self.assertTrue(entries_w)
            self.assertEqual(sum(int(r['ticks']) for r in entries_w), 4800000)
            self.assertTrue(all(int(r['exec']) > 0 for r in entries_w))
            self.assertTrue(all(int(r['imiss']) == int(r['dmiss']) == 0 for r in entries_w))

    def test_storage_region_and_rom_attribution(self):
        p = self.path
        baseline = self.run_image(powercut_image())
        profiled = self.run_image(powercut_image(), {
            'HOT_PROFILE': str(p/'hot.csv'),
            'STORAGE_PROFILE': str(p/'storage.csv'),
            'STORAGE_UART': str(p/'storage.tsv'),
            'STORAGE_REGIONS': 'payload:6000:7000,fs:7000:100000',
            'STORAGE_BIN_US': '10000'})
        self.assertEqual(baseline, profiled)
        data = rows(p/'storage.csv')
        self.assertEqual(sum(int(r['rom_calls']) for r in data), 1)
        self.assertEqual(sum(int(r['rom_bytes']) for r in data), 4)
        payload = [r for r in data if int(r['rom_calls'])]
        self.assertEqual(payload[0]['region'], 'payload')
        self.assertIn('# dropped_events=0', (p/'storage.csv').read_text())
        self.assertIn('ets Jan', (p/'storage.tsv').read_text())
        rom = [r for r in rows(p/'hot.csv') if r['pc'] == '40004b1c']
        self.assertEqual(len(rom), 1)
        self.assertEqual(rom[0]['rom_calls'], '1')
        self.assertGreater(int(rom[0]['ticks']), 0)

    def test_mapped_data_and_instruction_refills(self):
        p = self.path
        self.assertEqual(self.run_image(mapped_image()), self.run_image(mapped_image(), {
            'HOT_PROFILE': str(p/'hot.csv'),
            'STORAGE_PROFILE': str(p/'storage.csv'),
            'STORAGE_REGIONS': 'code:1000:2000,data:fc0:1000',
        }))
        storage = {r['region']: r for r in rows(p/'storage.csv')}
        self.assertEqual(storage['code']['instruction_refills'], '1')
        self.assertEqual(storage['code']['data_refills'], '0')
        self.assertEqual(storage['data']['instruction_refills'], '0')
        self.assertEqual(storage['data']['data_refills'], '1')
        self.assertEqual(storage['data']['mapped_words'], '1')
        hot = {r['pc']: r for r in rows(p/'hot.csv')}['40201000']
        self.assertEqual(hot['exec'], '1')
        self.assertEqual(hot['imiss'], '1')
        self.assertEqual(hot['dmiss'], '1')
        self.assertGreater(int(hot['fetch_stall_ticks']), 0)
        self.assertGreater(int(hot['data_stall_ticks']), 0)
        self.assertGreater(int(hot['ticks']),
                           int(hot['fetch_stall_ticks']) + int(hot['data_stall_ticks']))

    def test_invalid_config(self):
        for env in (
            {'HOT_PROFILE': str(self.path/'hot.csv'), 'HOT_WINDOWS_MS': '10:40,30:80'},
            {'STORAGE_PROFILE': str(self.path/'storage.csv'),
             'STORAGE_REGIONS': 'a:0:100,b:50:200'},
            {'STORAGE_PROFILE': str(self.path/'storage.csv'),
             'STORAGE_BIN_US': '0'},
        ):
            with self.subTest(env=env):
                self.assertEqual(self.run_image(idle_image(), env, False).returncode, 2)


if __name__ == '__main__':
    unittest.main()
