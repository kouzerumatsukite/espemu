"""Exercise the UART record validator and balanced HWTEST19 assignment."""
import importlib.util
from pathlib import Path
import unittest

PATH = Path(__file__).resolve().parents[1] / 'examples/hwtest/analyze_program_controls.py'
spec = importlib.util.spec_from_file_location('analyze_program_controls', PATH)
module = importlib.util.module_from_spec(spec)
spec.loader.exec_module(module)


def complete_log():
    lines = ['CPU_MHz=160']
    for r in range(8):
        for s in range(16):
            for p in range(16):
                lines.append(f'P,{r},{s},{p},{(p+s+r)%4},{100+r}')
    lines.append('PASS: 2048 writes; all rounds blank-checked and verified.')
    return '\n'.join(lines)


class ProgramControlsTests(unittest.TestCase):
    def test_valid_records_form_balanced_matched_pairs(self):
        mhz, rows = module.parse(complete_log())
        self.assertEqual(mhz, 160)
        for sector in range(16):
            for page in range(16):
                self.assertEqual({rows[r, sector, page][0] for r in range(4)}, set(range(4)))
                for r in range(4):
                    self.assertEqual(rows[r, sector, page][0], rows[r + 4, sector, page][0])
        for direction in (0, 1):
            for pattern in range(4):
                for sp in range(2):
                    for pp in range(2):
                        matching = [(r, s, p) for (r, s, p), (k, _) in rows.items()
                                    if r // 4 == direction and k == pattern and s % 2 == sp and p % 2 == pp]
                        self.assertEqual(len(matching), 64)

    def test_rejects_incomplete_corrupt_or_duplicate_logs(self):
        log = complete_log()
        for bad in (log.replace('P,0,0,0,0,100\n', ''),
                    log.replace('P,0,0,0,0,100', 'P,0,0,0,3,100'),
                    log.replace('P,0,0,0,0,100', 'P,0,0,0,0,100\nP,0,0,0,0,100'),
                    log.replace('PASS: 2048 writes; all rounds blank-checked and verified.', '')):
            with self.subTest(bad=bad[:50]):
                with self.assertRaises(ValueError):
                    module.parse(bad)


if __name__ == '__main__':
    unittest.main()
