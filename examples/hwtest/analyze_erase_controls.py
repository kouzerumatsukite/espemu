#!/usr/bin/env python3
"""Validate and summarize HWTEST20 UART records (never accesses a board)."""
import argparse
import re
import statistics
from collections import defaultdict
from pathlib import Path

SECTORS, STEPS, PAGES = 256, 10, 4096
STEP_NAMES = ('unknown start, asc', 'blank start, asc', 'all-00, asc', 'all-00, asc (repeat)',
              'all-00, desc', 'all-00, strided', 'all-00, asc + 200 ms idle',
              'all-FE, asc', 'all-AA, asc', 'sparse (page 0 = 00), asc')
PROG_STEPS = (2, 7, 8)
PASS_LINE = 'PASS: 2560 erases, 12288 timed writes; all passes verified.'
E_RE = re.compile(r'^E,(\d+),(\d+),(\d+),(\d+),(\d+)$')
W_RE = re.compile(r'^W,(\d+),(\d+),(\d+),(\d+)$')


def order(step, k):
    return {4: SECTORS - 1 - k, 5: (k * 37) & 255}.get(step, k)


def parse(text):
    mhz = re.findall(r'CPU_MHz=(80|160)', text)
    if not mhz or PASS_LINE not in text:
        raise ValueError('missing clock or final PASS (capture the complete UART log)')
    erase, prog = {}, {}
    for line in text.splitlines():
        line = line.strip()
        if line.startswith('E,'):
            m = E_RE.fullmatch(line)
            if not m:
                raise ValueError(f'malformed record: {line!r}')
            st, s, k, dt, at = map(int, m.groups())
            if not (0 <= st < STEPS and 0 <= s < SECTORS and 0 <= k < SECTORS and order(st, k) == s and dt > 0):
                raise ValueError(f'invalid record: {line!r}')
            if (st, s) in erase:
                raise ValueError(f'duplicate record {(st, s)}')
            erase[st, s] = (k, dt, at)
        elif line.startswith('W,'):
            m = W_RE.fullmatch(line)
            if not m:
                raise ValueError(f'malformed record: {line!r}')
            slot, st, i, dt = map(int, m.groups())
            if not (slot < 3 and st == PROG_STEPS[slot] and 0 <= i < PAGES and dt > 0):
                raise ValueError(f'invalid record: {line!r}')
            if (slot, i) in prog:
                raise ValueError(f'duplicate record {(slot, i)}')
            prog[slot, i] = dt * 4
    if len(erase) != STEPS * SECTORS or len(prog) != 3 * PAGES:
        raise ValueError(f'expected {STEPS * SECTORS} erase and {3 * PAGES} write records, got {len(erase)} and {len(prog)}')
    return int(mhz[-1]), erase, prog


def pct(xs, q):
    xs = sorted(xs)
    return xs[min(len(xs) - 1, int(q * len(xs)))]


def summarize(mhz, erase, prog):
    ms = lambda c: c / mhz / 1000
    out = []
    for st in range(STEPS):
        xs = [ms(erase[st, s][1]) for s in range(SECTORS)]
        fast = sum(x < 40 for x in xs)
        out.append(f'step {st} ({STEP_NAMES[st]}): mean {statistics.fmean(xs):.2f} ms, p05 {pct(xs, .05):.2f}, '
                   f'p50 {pct(xs, .5):.2f}, p95 {pct(xs, .95):.2f}; <40 ms: {fast}, >=40 ms: {SECTORS - fast}')
    out.append('Per-sector erase correlation with step 2 (all-00, asc):')
    base = [erase[2, s][1] for s in range(SECTORS)]
    for st in range(STEPS):
        if st == 2:
            continue
        xs = [erase[st, s][1] for s in range(SECTORS)]
        out.append(f'  step {st}: r={corr(base, xs):+.3f}; best shift {best_shift(base, xs)}')
    out.append('Erase time by sector index within 64 KiB block (step 2, mean ms):')
    out.append('  ' + ' '.join(f'{statistics.fmean(ms(erase[2, s][1]) for s in range(b, SECTORS, 16)):.1f}' for b in range(16)))
    for slot, st in enumerate(PROG_STEPS):
        xs = [ms(prog[slot, i]) * 1000 for i in range(PAGES)]
        out.append(f'program step {st}: mean {statistics.fmean(xs):.2f} us, p50 {pct(xs, .5):.2f}, p95 {pct(xs, .95):.2f}, '
                   f'p99 {pct(xs, .99):.2f}, max {max(xs):.2f}')
        thirds = [statistics.fmean(xs[i * PAGES // 4:(i + 1) * PAGES // 4]) for i in range(4)]
        out.append('  mean by quarter of range: ' + ' '.join(f'{t:.2f}' for t in thirds))
    return '\n'.join(out)


def corr(a, b):
    ma, mb = statistics.fmean(a), statistics.fmean(b)
    num = sum((x - ma) * (y - mb) for x, y in zip(a, b))
    den = (sum((x - ma) ** 2 for x in a) * sum((y - mb) ** 2 for y in b)) ** .5
    return num / den if den else float('nan')


def best_shift(a, b):
    best = max(range(-32, 33), key=lambda k: corr([a[(s + k) % SECTORS] for s in range(SECTORS)], b)
               if statistics.pstdev(b) else 0)
    return f'{best:+d} (r={corr([a[(s + best) % SECTORS] for s in range(SECTORS)], b):+.3f})' if statistics.pstdev(b) else 'n/a'


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument('uart_log')
    args = p.parse_args()
    print(summarize(*parse(Path(args.uart_log).read_text(errors='replace'))))


if __name__ == '__main__':
    main()
