#!/usr/bin/env python3
"""Decode a hwtest11 sigrok capture: D0=GPIO5 sync, D1=GPIO4 sig, D2=GPIO15 BCK, D3=GPIO2 WS, D4=GPIO3 DATA."""
import sys, zipfile, re
import numpy as np

EXPECTED = [(((i & 1) and 0xA5A50000) or 0x5A5A0000) + (i << 8) + 0x34 for i in range(16)]
WANT_BCK_MHZ = {1: 1.0, 2: 2.0, 3: 0.5}

def edges(x):
    return np.flatnonzero(np.diff(x)) + 1

def main():
    if len(sys.argv) < 2:
        sys.exit(f"usage: {sys.argv[0]} CAPTURE.sr")
    z = zipfile.ZipFile(sys.argv[1])
    meta = z.read('metadata').decode()
    m = re.search(r'samplerate=([\d.]+)\s*(MHz|kHz|Hz)', meta)
    if not m:
        sys.exit("error: samplerate not found in metadata")
    rate = float(m.group(1)) * {'MHz': 1e6, 'kHz': 1e3, 'Hz': 1.0}[m.group(2)]
    chunks = sorted((n for n in z.namelist() if n.startswith('logic-1-')), key=lambda n: int(n.rsplit('-', 1)[1]))
    d = np.frombuffer(b''.join(z.read(n) for n in chunks), dtype=np.uint8)
    us = 1e6 / rate

    sync, sig, bck, ws, dat = ((d >> c) & 1 for c in range(5))
    se = edges(sync)
    frames = []
    cal_w = None
    for i in range(len(se) - 1):
        if sync[se[i]] == 1:
            w = (se[i + 1] - se[i]) * us
            if 900 < w < 1100:
                cal_w = w
            elif w > 5000:
                frames.append((se[i], se[i + 1], cal_w))

    print(f"capture {len(d)/rate*1e3:.2f} ms at {rate/1e6:g} MS/s; complete frames: {len(frames)}")
    if not frames:
        sys.exit("error: no complete frames found")

    ok = True
    total_bursts = 0
    for fi, (fa, fb, cw) in enumerate(frames):
        sge = edges(sig[fa:fb]) + fa
        pulses = [(sge[i], sge[i + 1]) for i in range(0, len(sge) - 1, 2) if sig[sge[i]] == 1]
        groups = []
        for a, b in pulses:
            if not groups or (a - groups[-1][-1][1]) * us > 100:
                groups.append([(a, b)])
            else:
                groups[-1].append((a, b))
        if fi < 2:
            clk = f"{80000/cw:.2f} MHz" if cw else "?"
            print(f"--- frame {fi} (cal={cw:.2f} us -> {clk})" if cw else f"--- frame {fi}")
        if len(groups) != 3:
            print(f"ERROR frame {fi}: expected 3 variant pulse groups, got {len(groups)}")
            ok = False
            continue
        for g in groups:
            v = len(g)
            g_end = g[-1][1]
            idx_g = groups.index(g)
            nxt = groups[idx_g + 1][0][0] if idx_g + 1 < len(groups) else fb
            start_win = g_end + int(50 / us)
            if start_win >= nxt:
                print(f"ERROR frame {fi} var {v}: empty window")
                ok = False
                continue
            be = edges(bck[start_win:nxt]) + start_win
            rises = be[bck[be] == 1]
            falls = be[bck[be] == 0]
            if len(rises) < 64 or len(falls) < 64:
                print(f"ERROR frame {fi} var {v}: too few BCK edges ({len(rises)} rises)")
                ok = False
                continue
            bck_per = float(np.mean(np.diff(rises))) * us
            bck_mhz = 1.0 / bck_per
            want_bck = WANT_BCK_MHZ.get(v)
            if want_bck is None or abs(bck_mhz - want_bck) / want_bck > 0.01:
                print(f"ERROR frame {fi} var {v}: BCK {bck_mhz:.4f} MHz != {want_bck}")
                ok = False

            we_all = edges(ws[be[0]:be[-1] + 1]) + be[0]
            de_all = edges(dat[be[0]:be[-1] + 1]) + be[0]
            w_rises = we_all[ws[we_all] == 1]
            ws_per = float(np.mean(np.diff(w_rises))) * us if len(w_rises) > 1 else 0.0
            ws_khz = 1000.0 / ws_per if ws_per > 0 else 0.0
            want_ws = (bck_mhz * 1000.0) / 32.0
            if abs(ws_khz - want_ws) / want_ws > 0.01:
                print(f"ERROR frame {fi} var {v}: WS {ws_khz:.3f} kHz != {want_ws:.3f} kHz")
                ok = False

            # Check WS and DATA transitions align to BCK falling edges (at coarse sampling like 4 samples/BCK, allow a 1-sample df==dr==1 tie)
            samp_per_bck = bck_per / us
            for name, evs in [('WS', we_all), ('DATA', de_all)]:
                if len(evs):
                    # Sample each transition against nearest fall and rise via searchsorted
                    def min_dist(arr, q):
                        pos = np.searchsorted(arr, q)
                        d_hi = np.where(pos < len(arr), np.abs(arr[np.minimum(pos, len(arr) - 1)] - q), np.inf)
                        d_lo = np.where(pos > 0, np.abs(q - arr[np.maximum(pos - 1, 0)]), np.inf)
                        return np.minimum(d_lo, d_hi)
                    df = min_dist(falls, evs)
                    dr = min_dist(rises, evs)
                    bad_phase = (df >= dr) if samp_per_bck >= 8 else (df > dr)
                    bad = int(np.count_nonzero(df > 1) + np.count_nonzero(bad_phase))
                    if bad:
                        print(f"ERROR frame {fi} var {v}: {bad} {name} edges not aligned to BCK fall (max_df={df.max():.1f})")
                        ok = False

            ws_bits = ws[rises]
            dat_bits = dat[rises]
            pat = np.array([(EXPECTED[0] >> (31 - b)) & 1 for b in range(32)], dtype=np.uint8)
            pos = -1
            for k in range(min(160, len(dat_bits) - 32)):
                if np.array_equal(dat_bits[k:k + 32], pat) and ws_bits[k] == 0 and ws_bits[k + 16] == 1:
                    pos = k
                    break
            if pos < 32:
                print(f"ERROR frame {fi} var {v}: word0 not found with >=32 leading rises (pos={pos})")
                ok = False
                continue

            # Preceding 32 rises must be L:0000 H:0000; frame 0 var 1 (cold) must have 64 zero rises
            if not (np.all(ws_bits[pos - 32:pos - 16] == 0) and np.all(ws_bits[pos - 16:pos] == 1) and
                    np.all(dat_bits[pos - 32:pos] == 0)):
                print(f"ERROR frame {fi} var {v}: expected L:0000 H:0000 immediately before word0")
                ok = False
            if fi == 0 and v == 1:
                if pos != 64 or not np.all(dat_bits[:64] == 0):
                    print(f"ERROR frame 0 var 1: expected 64 zero rises on cold start, got pos={pos}")
                    ok = False

            nwords = (len(dat_bits) - pos) // 32
            if nwords < 17:
                print(f"ERROR frame {fi} var {v}: only {nwords} complete words after word0")
                ok = False
                continue
            words = []
            for wi in range(nwords):
                s = pos + wi * 32
                if not (np.all(ws_bits[s:s + 16] == 0) and np.all(ws_bits[s + 16:s + 32] == 1)):
                    print(f"ERROR frame {fi} var {v}: WS framing broken at word {wi}")
                    ok = False
                    break
                val = 0
                for bit in dat_bits[s:s + 32]:
                    val = (val << 1) | int(bit)
                words.append(val)
            if len(words) == nwords:
                if words[:16] != EXPECTED:
                    print(f"ERROR frame {fi} var {v}: data mismatch {[hex(x) for x in words[:16]]}")
                    ok = False
                if not all(x == EXPECTED[15] for x in words[16:]):
                    bad_i = next(i for i in range(16, len(words)) if words[i] != EXPECTED[15])
                    print(f"ERROR frame {fi} var {v}: underrun word {bad_i} = 0x{words[bad_i]:08X} != 0x{EXPECTED[15]:08X}")
                    ok = False
            total_bursts += 1
            if fi < 2:
                print(f"  var {v}: BCK={bck_mhz:.4f} MHz  WS={ws_khz:.3f} kHz  lead={pos:2d}  words={nwords:2d} (16 exact + {nwords-16} underrun 0x{EXPECTED[15]:08X})")

    if not ok:
        sys.exit(1)
    print(f"OK: {total_bursts} bursts across {len(frames)} frames matched (BCK, WS, fall-edge align, pipeline, 16 words, underrun repeat)")

if __name__ == '__main__':
    main()
