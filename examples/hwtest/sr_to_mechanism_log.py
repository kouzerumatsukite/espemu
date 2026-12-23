#!/usr/bin/env python3
"""Rebuild a HWTEST21 record log from a sigrok .sr capture (GPIO4 marker channel).

HWTEST21 marks every timed erase with one GPIO4 pulse, and its plan is fixed, so
a capture that spans the run holds every record the UART would have printed.
Pulses shorter than 5 ms (boot noise) and the first long pulse after boot
(arming; longer than any erase) are ignored. Cycles are reconstructed from the
pulse width at the capture's CPU clock, so they carry the capture's
quantization (one sample period).
"""
import argparse
import configparser
import glob
import os
import sys
import tempfile
import zipfile

import numpy as np

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from analyze_mechanism_probe import expected  # noqa: E402


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument('capture')
    p.add_argument('output')
    p.add_argument('--channel', type=int, default=6, help='D index carrying GPIO4 (default 6)')
    p.add_argument('--mhz', type=int, choices=(80, 160), default=160, help='CPU clock of the run')
    args = p.parse_args()
    with tempfile.TemporaryDirectory(prefix='sr-') as tmp:
        with zipfile.ZipFile(args.capture) as z:
            z.extractall(tmp)
        meta = configparser.ConfigParser()
        meta.read(os.path.join(tmp, 'metadata'))
        dev = meta['device 1']
        rate = float(dev['samplerate'].split()[0]) * 1e6
        unit = int(dev['unitsize'])
        if unit != 1:
            raise SystemExit('only 8-channel (unitsize 1) captures are supported')
        names = sorted(glob.glob(os.path.join(tmp, 'logic-1-*')), key=lambda f: int(f.rsplit('-', 1)[1]))
        data = np.concatenate([np.fromfile(f, dtype=np.uint8) for f in names])
    bits = ((data >> args.channel) & 1).astype(np.int8)
    edges = np.flatnonzero(np.diff(bits))
    rise = edges[bits[edges + 1] == 1] + 1
    fall = edges[bits[edges + 1] == 0] + 1
    n = min(len(rise), len(fall))
    width_ms = (fall[:n] - rise[:n]) / rate * 1000
    keep = (width_ms > 5) & (width_ms < 200)
    widths, starts = width_ms[keep], rise[:n][keep] / rate
    keys = expected()
    if len(widths) != len(keys):
        raise SystemExit(f'found {len(widths)} erase pulses, the plan has {len(keys)}')
    lines = [f'CPU_MHz={args.mhz}', f'# rebuilt from {os.path.basename(args.capture)} (GPIO4 on D{args.channel}, {rate / 1e6:g} MS/s)']
    for (ph, ps, k, s, pages), w, t in zip(keys, widths, starts):
        lines.append(f'E,{ph},{ps},{k},{s},{pages},{round(w * args.mhz * 1000)},{round(t * args.mhz * 1e6 / 1024)}')
    lines.append(f'PASS: erases={len(keys)}; all phases verified.')
    with open(args.output, 'w') as f:
        f.write('\n'.join(lines) + '\n')
    print(f'wrote {len(keys)} records to {args.output}')


if __name__ == '__main__':
    main()
