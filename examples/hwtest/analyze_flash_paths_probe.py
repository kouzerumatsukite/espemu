#!/usr/bin/env python3
"""Validate and summarize HWTEST22 UART records (never accesses a board)."""
import argparse
import re
import statistics
from pathlib import Path

PHASES = (  # (phase, passes, records per pass)
    (0, 3, 20), (1, 1, 12), (2, 3, 32), (3, 2, 8), (4, 1, 64))
PASS_RE = re.compile(r'PASS: records=(\d+); all phases verified\.')
B_RE = re.compile(r'^B,(\d+),(\d+),(\d+),(\d+),(\d+),(\d+),(\d+)$')
NAMES = {0: 'ROM block erase', 1: 'ROM block erase, same block', 2: 'direct sector erase (WIP)',
         3: 'direct block erase (WIP)', 4: 'direct 64-byte page program (WIP)'}


def total():
    return sum(p * n for _, p, n in PHASES)


def parse(text):
    m = re.search(r'CPU_MHz=(\d+)', text)
    if not m:
        raise ValueError('missing CPU_MHz')
    mhz = int(m.group(1))
    done = PASS_RE.search(text)
    if not done or int(done.group(1)) != total():
        raise ValueError('missing or wrong PASS record count')
    recs, seen = [], set()
    for line in text.splitlines():
        r = B_RE.match(line.strip())
        if not r:
            continue
        phase, pass_, k, state, idx, cmd, busy = map(int, r.groups())
        key = (phase, pass_, k)
        if key in seen:
            raise ValueError(f'duplicate record {key}')
        seen.add(key)
        recs.append((phase, pass_, k, state, idx, cmd / (mhz * 1000.0), busy / (mhz * 1000.0)))
    want = {(ph, ps, k) for ph, passes, n in PHASES for ps in range(passes) for k in range(n)}
    if seen != want:
        raise ValueError('records do not match the expected schedule')
    return mhz, recs


def summarize(mhz, recs):
    out = [f'HWTEST22 at {mhz} MHz: {len(recs)} records (times in ms)']
    for ph in sorted(NAMES):
        for st in sorted({r[3] for r in recs if r[0] == ph}):
            v = [r[6] for r in recs if r[0] == ph and r[3] == st]
            out.append(f'{NAMES[ph]:36s} state {st}: n={len(v):3d} mean {statistics.fmean(v):9.3f} '
                       f'min {min(v):9.3f} max {max(v):9.3f}')
    return '\n'.join(out)


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument('log', type=Path)
    a = p.parse_args()
    print(summarize(*parse(a.log.read_text(errors='replace'))))


if __name__ == '__main__':
    main()
