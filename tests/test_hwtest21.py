"""Exercise the HWTEST21 UART record validator."""
import importlib.util
from pathlib import Path
import unittest

PATH = Path(__file__).resolve().parents[1] / 'examples/hwtest/analyze_mechanism_probe.py'
spec = importlib.util.spec_from_file_location('analyze_mechanism_probe', PATH)
module = importlib.util.module_from_spec(spec)
spec.loader.exec_module(module)


def complete_log():
    keys = module.expected()
    lines = ['CPU_MHz=160']
    for i, (ph, ps, k, s, pages) in enumerate(keys):
        lines.append(f'E,{ph},{ps},{k},{s},{pages},{4480000 + (i % 7) * 100},{i * 10}')
    lines.append(f'PASS: erases={len(keys)}; all phases verified.')
    return '\n'.join(lines)


class MechanismProbeTests(unittest.TestCase):
    def test_valid_log_parses_and_summarizes(self):
        mhz, items = module.parse(complete_log())
        self.assertEqual((mhz, len(items)), (160, 3576))
        self.assertIn('order 8 (column-major)', module.summarize(mhz, items))

    def test_orders_are_permutations(self):
        for o in range(module.ND):
            self.assertEqual(sorted(module.order_sector(o, k) for k in range(256)), list(range(256)))

    def test_rejects_incomplete_corrupt_or_duplicate_logs(self):
        log = complete_log()
        first = log.splitlines()[1]
        for bad in (log.replace(first + '\n', ''),
                    log.replace(first, first.replace('E,0,0,0,5,', 'E,0,0,0,6,')),
                    log.replace(first, first + '\n' + first),
                    log.replace('PASS: erases=3576', 'PASS: erases=3575')):
            with self.subTest(bad=bad[:40]):
                with self.assertRaises(ValueError):
                    module.parse(bad)


if __name__ == '__main__':
    unittest.main()
