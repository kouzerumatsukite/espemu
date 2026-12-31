"""ESP32 selection in the CLI and the profile API behind the web UI (needs build/esp32emu and build/esp8266emu)."""
import importlib.util
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
ESP8266 = ROOT / 'build/esp8266emu'
ESP32 = ROOT / 'build/esp32emu'
SELFTEST = ROOT / 'examples/esp32/selftest/selftest.elf'
SMPTEST = ROOT / 'tests/esp32/smptest/smptest.elf'

spec = importlib.util.spec_from_file_location('gui_server', ROOT / 'gui/server.py')
server = importlib.util.module_from_spec(spec)
spec.loader.exec_module(server)


class Esp32CliTests(unittest.TestCase):
    def test_chip_esp32_hands_over_to_esp32emu(self):
        with tempfile.TemporaryDirectory() as tmp:
            lines = Path(tmp) / 'lines.txt'
            r = subprocess.run([str(ESP8266), '--chip', 'esp32', '--flash', str(SELFTEST), '--symmap', str(SELFTEST),
                                '--max-seconds', '0.3', '--cpenable', '--line-profile', str(lines)],
                               capture_output=True, timeout=60)
            self.assertEqual(r.returncode, 0, r.stderr)
            self.assertIn(b'ST DONE', r.stdout)
            self.assertIn(b'[esp32]', r.stderr)
            self.assertIn('# addr exec cycles', lines.read_text())

    def test_esp8266_options_that_have_no_meaning_are_refused(self):
        r = subprocess.run([str(ESP8266), '--chip', 'esp32', '--flash-size', '4194304', str(SELFTEST)],
                           capture_output=True, timeout=10)
        self.assertEqual(r.returncode, 2)
        self.assertIn(b'--flash-size is not supported with --chip esp32', r.stderr)

    def test_sdl_gui_is_refused_with_a_pointer(self):
        r = subprocess.run([str(ESP8266), '--chip', 'esp32', '--gui', str(SELFTEST)], capture_output=True, timeout=10)
        self.assertEqual(r.returncode, 2)
        self.assertIn(b'web GUI', r.stderr)

    def test_other_chips_still_select_esp8266_profiles(self):
        r = subprocess.run([str(ESP8266), '--chip', 'esp32s3', '--no-stdin'], capture_output=True, timeout=10)
        self.assertEqual(r.returncode, 2)
        self.assertIn(b'unknown chip profile', r.stderr)


class Esp32ProfileApiTests(unittest.TestCase):
    def test_profile_rows_and_stalls(self):
        res = server.run_esp32_profile(SELFTEST.read_bytes(), SELFTEST.read_bytes(), 100.0, True, '', 0)
        names = {f['name']: f for f in res['functions']}
        self.assertIn('fib', names)
        fib = names['fib']
        self.assertGreater(fib['calls'], 1000)
        self.assertEqual(set(fib['stall']), set(server.ESP32_CATS))
        self.assertEqual(sum(f['self'] for f in res['functions']) <= res['stats']['cycles'], True)
        self.assertIn('call_start_cpu0;fib', res['folded'])
        self.assertIn('ST DONE', res['uart'])

    def test_app_cpu_profile_is_separate(self):
        res = server.run_esp32_profile(SMPTEST.read_bytes(), SMPTEST.read_bytes(), 100.0, True, '', 0)
        self.assertEqual(res['functions'][0]['name'], 'call_start_cpu0')
        self.assertTrue(res['app'])
        self.assertEqual(res['app']['functions'][0]['name'], 'app_main')
        self.assertNotIn('app_main', {f['name'] for f in res['functions']})
        self.assertIn('app_main', res['app']['folded'])
        single = server.run_esp32_profile(SELFTEST.read_bytes(), SELFTEST.read_bytes(), 50.0, True, '', 0)
        self.assertIsNone(single['app'])

    def test_prof_from_and_bad_image(self):
        res = server.run_esp32_profile(SELFTEST.read_bytes(), None, 100.0, True, 'fib', 0)
        self.assertTrue(res['functions'])
        with self.assertRaises(server.BodyError):
            server.run_esp32_profile(b'\x00' * 64, None, 10.0, False, '', 0)

    def test_parser_skips_comments_and_malformed_rows(self):
        text = ('# header\n'
                ' 50.00 100 200 3 40 2.50 | 1 2 3 4 5 6 7 8 | foo\n'
                'garbage\n')
        rows = server.parse_esp32_functions(text)
        self.assertEqual(len(rows), 1)
        self.assertEqual((rows[0]['name'], rows[0]['stall']['rom'], rows[0]['calls']), ('foo', 8, 3))


if __name__ == '__main__':
    unittest.main()
