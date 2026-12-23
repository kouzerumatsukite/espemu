"""Exercise the HWTEST22 UART record validator."""
import importlib.util
from pathlib import Path
import unittest

PATH = Path(__file__).resolve().parents[1] / 'examples/hwtest/analyze_flash_paths_probe.py'
spec = importlib.util.spec_from_file_location('analyze_flash_paths_probe', PATH)
module = importlib.util.module_from_spec(spec)
spec.loader.exec_module(module)


def complete_log():
    lines = ['CPU_MHz=160']
    for ph, passes, n in module.PHASES:
        for ps in range(passes):
            for k in range(n):
                lines.append(f'B,{ph},{ps},{k},{k & 1},{k},{100 + k},{4480000 + k * 1000}')
    lines.append(f'PASS: records={module.total()}; all phases verified.')
    return '\n'.join(lines)


class FlashPathsTests(unittest.TestCase):
    def test_valid_log_parses_and_summarizes(self):
        mhz, recs = module.parse(complete_log())
        self.assertEqual((mhz, len(recs)), (160, 248))
        self.assertIn('direct sector erase (WIP)', module.summarize(mhz, recs))

    def test_rejects_incomplete_or_duplicate_logs(self):
        log = complete_log()
        first = log.splitlines()[1]
        for bad in (log.replace(first + '\n', ''), log.replace(first, first + '\n' + first),
                    log.replace('PASS: records=248', 'PASS: records=247')):
            with self.subTest(bad=bad[:40]):
                with self.assertRaises(ValueError):
                    module.parse(bad)


if __name__ == '__main__':
    unittest.main()
