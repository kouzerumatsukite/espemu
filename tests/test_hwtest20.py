"""Exercise the HWTEST20 UART record validator."""
import importlib.util
from pathlib import Path
import unittest

PATH = Path(__file__).resolve().parents[1] / 'examples/hwtest/analyze_erase_controls.py'
spec = importlib.util.spec_from_file_location('analyze_erase_controls', PATH)
module = importlib.util.module_from_spec(spec)
spec.loader.exec_module(module)


def complete_log():
    lines = ['CPU_MHz=160']
    for st in range(10):
        for k in range(256):
            lines.append(f'E,{st},{module.order(st, k)},{k},{4480000 + k},{k * 100}')
    for slot, st in enumerate(module.PROG_STEPS):
        for i in range(4096):
            lines.append(f'W,{slot},{st},{i},{23800}')
    lines.append(module.PASS_LINE)
    return '\n'.join(lines)


class EraseControlsTests(unittest.TestCase):
    def test_valid_log_parses_and_summarizes(self):
        mhz, erase, prog = module.parse(complete_log())
        self.assertEqual((mhz, len(erase), len(prog)), (160, 2560, 12288))
        self.assertIn('step 5 (all-00, strided)', module.summarize(mhz, erase, prog))

    def test_orders_are_permutations(self):
        for st in range(10):
            self.assertEqual(sorted(module.order(st, k) for k in range(256)), list(range(256)))

    def test_rejects_incomplete_corrupt_or_duplicate_logs(self):
        log = complete_log()
        for bad in (log.replace('E,0,0,0,4480000,0\n', ''),
                    log.replace('E,4,255,0,', 'E,4,0,0,'),
                    log.replace('W,1,7,0,23800', 'W,1,8,0,23800'),
                    log.replace('E,0,0,0,4480000,0', 'E,0,0,0,4480000,0\nE,0,0,0,4480000,0'),
                    log.replace(module.PASS_LINE, '')):
            with self.subTest(bad=bad[:40]):
                with self.assertRaises(ValueError):
                    module.parse(bad)


if __name__ == '__main__':
    unittest.main()
