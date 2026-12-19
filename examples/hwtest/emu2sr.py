#!/usr/bin/env python3
"""Turn an esp8266emu --gpio-csv file into a sigrok-style .sr zip.
Usage: emu2sr.py emu.csv emu.sr [pin:ch,...]   (default mapping: 5:0,4:1,11:2,6:6 for decode16.py)
"""
import sys, zipfile, csv
import numpy as np
src, dst = sys.argv[1], sys.argv[2]
map_spec = sys.argv[3] if len(sys.argv) > 3 else '5:0,4:1,11:2,6:6'
pinbit = {}
for item in map_spec.split(','):
    p, c = item.split(':')
    pinbit[int(p)] = int(c)
rate = 48e6
ev = []
with open(src) as f:
    for r in csv.DictReader(f):
        p = int(r['pin'])
        if p in pinbit: ev.append((float(r['time_ns']), pinbit[p], int(r['level'])))
end = ev[-1][0] + 1e6
n = int(end * 1e-9 * rate)
d = np.empty(n, dtype=np.uint8)
state = 0
for p, b in pinbit.items():
    if p not in (0, 4, 5, 6, 15):
        state |= 1 << b
prev_i = 0
for t, b, lv in ev:
    i = min(max(0, int(t * 1e-9 * rate)), n)
    if i > prev_i:
        d[prev_i:i] = state
        prev_i = i
    state = (state | (1 << b)) if lv else (state & ~(1 << b))
d[prev_i:] = state
with zipfile.ZipFile(dst, 'w', zipfile.ZIP_DEFLATED) as z:
    z.writestr('version', '2')
    z.writestr('metadata', '[device 1]\ncapturefile=logic-1\ntotal probes=8\nsamplerate=48 MHz\nunitsize=1\n')
    z.writestr('logic-1-1', d.tobytes())
print(dst, n, 'samples')
