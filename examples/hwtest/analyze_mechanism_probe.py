#!/usr/bin/env python3
"""Validate and summarize HWTEST21 UART records (never accesses a board)."""
import argparse
import re
import statistics
from pathlib import Path

NA, NB, NCYC, NC, ND, SECTORS = 3, 2, 72, 3, 9, 256
SECTORS_A = (5, 100, 200)
PAIRS_B = ((5, 6), (5, 200))
DENS = (1, 2, 3, 4, 6, 8, 12, 16)
PASS_RE = re.compile(r'PASS: erases=(\d+); all phases verified\.')
E_RE = re.compile(r'^E,(\d+),(\d+),(\d+),(\d+),(\d+),(\d+),(\d+)$')
SLOW_MS = 40.0


def order_sector(order, k):
    if order == 0: return k
    if order == 1: return k ^ 1
    if order == 2: return 2 * k if k < 128 else 2 * (k - 128) + 1
    if order == 3: return (k * 3) & 255
    if order == 4: return (k * 5) & 255
    if order == 5: return (k * 17) & 255
    if order == 6: return (k * 19) & 255
    if order == 7: return (k * 37) & 255
    return ((k & 15) << 4) | (k >> 4)


def density(pass_, s):
    return DENS[(s & 7) if pass_ == 0 else ((s + 3) & 7) if pass_ == 1 else ((s * 5) & 7)]


def expected():
    keys = []
    for a in range(NA):
        keys += [(0, a, c, SECTORS_A[a], 16) for c in range(NCYC)]
    for b in range(NB):
        keys += [(1, b, c * 2 + w, PAIRS_B[b][w], 16) for c in range(NCYC) for w in range(2)]
    for p in range(NC):
        keys += [(2, p, s, s, density(p, s)) for s in range(SECTORS)]
    for o in range(ND):
        keys += [(3, o, k, order_sector(o, k), 16) for k in range(SECTORS)]
    return keys


def parse(text):
    mhz = re.findall(r'CPU_MHz=(80|160)', text)
    keys = expected()
    done = PASS_RE.search(text)
    if not mhz or not done or int(done.group(1)) != len(keys):
        raise ValueError('missing clock or final PASS (capture the complete UART log)')
    recs = {}
    for line in text.splitlines():
        line = line.strip()
        if not line.startswith('E,'):
            continue
        m = E_RE.fullmatch(line)
        if not m:
            raise ValueError(f'malformed record: {line!r}')
        ph, ps, k, s, pages, dt, at = map(int, m.groups())
        key = (ph, ps, k, s, pages)
        if key in recs:
            raise ValueError(f'duplicate record {key}')
        if dt <= 0:
            raise ValueError(f'invalid record: {line!r}')
        recs[key] = (dt, at)
    if set(recs) != set(keys):
        raise ValueError(f'records do not match the HWTEST21 plan ({len(recs)} of {len(keys)})')
    return int(mhz[-1]), [(key, recs[key]) for key in keys]


def flags(ms):
    return ''.join('S' if x >= SLOW_MS else 'f' for x in ms)


def runs(flag_string):
    out, cur, n = [], flag_string[0], 0
    for c in flag_string:
        if c == cur:
            n += 1
        else:
            out.append(f'{cur}{n}'); cur, n = c, 1
    out.append(f'{cur}{n}')
    return ' '.join(out)


def summarize(mhz, items):
    ms = lambda dt: dt / mhz / 1000
    by = {}
    for (ph, ps, k, s, pages), (dt, at) in items:
        by.setdefault((ph, ps), []).append((k, s, pages, ms(dt)))
    out = ['A: one sector, 72 cycles of program 16 pages / erase (S slow >=40 ms, f fast):']
    for a in range(NA):
        x = [v[3] for v in by[0, a]]
        out.append(f'  sector {SECTORS_A[a]}: mean {statistics.fmean(x):.1f} ms {flags(x)}')
    out.append('B: two sectors alternating, per-sector series:')
    for b in range(NB):
        for w in range(2):
            x = [v[3] for v in by[1, b] if v[1] == PAIRS_B[b][w]]
            out.append(f'  pair {PAIRS_B[b]} sector {PAIRS_B[b][w]}: mean {statistics.fmean(x):.1f} ms {flags(x)}')
        combined = [v[3] for v in by[1, b]]
        out.append(f'  pair {PAIRS_B[b]} interleaved: {flags(combined)}')
    out.append('C: erase time by programmed pages (mean ms; n):')
    for p in range(NC):
        cells = []
        for d in DENS:
            x = [v[3] for v in by[2, p] if v[2] == d]
            cells.append(f'{d}p {statistics.fmean(x):.1f} ({sum(t >= SLOW_MS for t in x)}/{len(x)} slow)')
        name = ('first d pages, d=s%8', 'last d pages, d=(s+3)%8', 'first d pages, d=5s%8')[p]
        out.append(f'  pass {p} ({name}): ' + '; '.join(cells))
    out.append('D: all-00 start, erase orders (run lengths by erase index):')
    names = ('asc', 'pairs swapped', 'evens then odds', 'stride 3', 'stride 5', 'stride 17', 'stride 19', 'stride 37', 'column-major')
    for o in range(ND):
        x = [v[3] for v in by[3, o]]
        out.append(f'  order {o} ({names[o]}): mean {statistics.fmean(x):.1f} ms, slow {sum(t >= SLOW_MS for t in x)}/256: '
                   + runs(flags(x))[:200])
    return '\n'.join(out)


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument('uart_log')
    args = p.parse_args()
    print(summarize(*parse(Path(args.uart_log).read_text(errors='replace'))))


if __name__ == '__main__':
    main()
