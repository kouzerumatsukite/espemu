#!/usr/bin/env python3
"""Validate and summarize HWTEST19 UART records (never accesses a board)."""
import argparse
import re
import statistics
from collections import defaultdict
from pathlib import Path

PATTERNS = ('FF', 'FE', 'AA', '00')
RECORD = re.compile(r'^P,(\d+),(\d+),(\d+),(\d+),(\d+)$')


def parse(text):
    mhz = re.findall(r'CPU_MHz=(80|160)', text)
    if not mhz or 'PASS: 2048 writes; all rounds blank-checked and verified.' not in text:
        raise ValueError('missing clock or final PASS (capture the complete UART log)')
    rows = {}
    for line in text.splitlines():
        if not line.startswith('P,'):
            continue
        m = RECORD.fullmatch(line.strip())
        if not m:
            raise ValueError(f'malformed record: {line!r}')
        r, s, p, pattern, cycles = map(int, m.groups())
        if not (0 <= r < 8 and 0 <= s < 16 and 0 <= p < 16 and
                pattern == (p + s + r) % 4 and cycles > 0):
            raise ValueError(f'invalid record: {line!r}')
        key = (r, s, p)
        if key in rows:
            raise ValueError(f'duplicate record {key}; provide one complete run')
        rows[key] = (pattern, cycles)
    if len(rows) != 2048:
        raise ValueError(f'expected 2048 unique records, got {len(rows)}')
    return int(mhz[-1]), rows


def summarize(mhz, rows):
    groups = defaultdict(list)
    pairs = defaultdict(list)
    for (r, s, p), (pattern, cycles) in rows.items():
        groups[pattern, 'reverse' if r >= 4 else 'forward'].append(cycles / mhz)
        if r < 4:
            other_pattern, other = rows[r + 4, s, p]
            assert pattern == other_pattern
            pairs[pattern].append((other - cycles) / mhz)
    for pattern, name in enumerate(PATTERNS):
        forward, reverse = groups[pattern, 'forward'], groups[pattern, 'reverse']
        print(f'{name}: n={len(forward)} per direction; forward mean={statistics.mean(forward):.3f} us; '
              f'reverse mean={statistics.mean(reverse):.3f} us; '
              f'paired reverse-forward mean={statistics.mean(pairs[pattern]):+.3f} us')
    print('Pattern, sector parity and page parity are balanced across rounds; '
          'direction remains confounded with early vs late rounds.')
    for pattern, name in enumerate(PATTERNS):
        for parity in (0, 1):
            values = [v / mhz for (r, s, p), (k, v) in rows.items() if k == pattern and p % 2 == parity]
            print(f'{name} page parity {parity}: n={len(values)} mean={statistics.mean(values):.3f} us')
    for sp in (0, 1):
        for pp in (0, 1):
            values = [v / mhz for (r, s, p), (k, v) in rows.items()
                      if k == 3 and s % 2 == sp and p % 2 == pp]
            print(f'00 sector parity {sp}, page parity {pp}: n={len(values)} '
                  f'mean={statistics.mean(values):.3f} us')


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('uart_log', type=Path)
    args = parser.parse_args()
    try:
        mhz, rows = parse(args.uart_log.read_text(errors='replace'))
        summarize(mhz, rows)
    except ValueError as e:
        parser.exit(2, f'{e}\n')


if __name__ == '__main__':
    main()
