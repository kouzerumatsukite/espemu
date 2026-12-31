#!/usr/bin/env python3
"""Read HWTEST24 output (examples/esp32/hwtest_system) from a board and from esp32emu and line them up.

usage: esp32_hwtest24_report.py BOARD.log [EMU.log] [--model OUT.txt]

Log lines: HWI <key> <value> | HWT <mhz> <name> <x100> <raw> | HWC <mhz> <name> <n> <cold x100> <warm x100> |
HWQ <mhz> <vector> <busy> <n> <min> <p50> <p90> <max> <mean> | HWK <mhz> <name> <values...>.
Prints the chip identification, every measurement next to the esp32emu cost-table field (or device) that
it calibrates, and what the cache probes say about line size, associativity and capacity. With --model,
writes an esp32emu --cycle-model file with the cache geometry and exception costs the board showed.
Standard library only.
"""
import re
import sys

TABLE = (   # (name regex, cost-table field or device it calibrates)
    (r'mem_ld_use_(dram|rom|rtc_fast)', 'load_lat (DRAM/ROM data load, 1 use)'),
    (r'mem_ld(2)?_iram_data', 'iram_load'),
    (r'mem_(ld|ld_use|ld2|st|st_memw|st_ld)_(uart0|gpio|timg0|rtc_cntl|efuse|spi1|i2s0)', 'periph_load_apb / periph_store_apb (APB device)'),
    (r'mem_(ld|ld_use|ld2|st|st_memw|st_ld)_dport', 'dport_load (DPORT)'),
    (r'mem_.*rtc_slow', 'RTC slow memory (not modelled separately)'),
    (r'mem_.*flash_dcache_hit', 'cache_hit'),
    (r'mem_', 'memory region access cost (informational)'),
    (r'syscall_entry', 'exc_entry'),
    (r'syscall_roundtrip', 'exc_entry + rfe'),
    (r'winchain', 'window overflow/underflow = exc_entry + rfe + spill code'),
    (r'(rsr|wsr|xsr|rur|wur|rsil|ssl|ssai|s32c1i)', 'special-register / misc instruction (jump, issue cost)'),
    (r'contention', 'APP CPU / shared bus (not modelled)'),
)


def parse(path):
    d = {'HWI': {}, 'HWT': {}, 'HWC': {}, 'HWQ': {}, 'HWK': [], 'X': {}}
    for ln in open(path, errors='replace'):
        f = ln.split()
        if not f:
            continue
        try:
            if f[0] == 'HWI' and len(f) >= 3:
                d['HWI'][f[1]] = f[2]
            elif f[0] == 'HWT' and len(f) == 5 and f[1].isdigit():
                d['HWT'][(int(f[1]), f[2])] = int(f[3]) / 100.0
            elif f[0] == 'HWC' and len(f) == 6:
                d['HWC'][(int(f[1]), f[2])] = (int(f[3]), int(f[4]) / 100.0, int(f[5]) / 100.0)
            elif f[0] == 'HWQ' and len(f) == 10:
                d['HWQ'][(int(f[1]), f[2], f[3])] = tuple(int(x) for x in f[4:])
            elif f[0] == 'HWK':
                d['HWK'].append(f[1:])
            elif f[0] in ('HWS', 'HWB', 'HWR', 'HWU', 'HWG') and len(f) >= 4 and f[1].isdigit():
                d['X'].setdefault(f[0], {})[(int(f[1]), f[2])] = ' '.join(f[3:])
        except ValueError:
            pass
    return d


def field_of(name):
    for rx, fld in TABLE:
        if re.search(rx, name):
            return fld
    return ''


def chip(hwi):
    if 'efuse_rd3_pkg_rev1_dis_app' not in hwi:
        return
    w3 = int(hwi['efuse_rd3_pkg_rev1_dis_app'], 16)
    w5 = int(hwi.get('efuse_rd5_rev2_vref', '0'), 16)
    pkg = (w3 >> 9) & 7
    rev1 = (w3 >> 15) & 1
    rev2 = (w5 >> 20) & 1
    rev = {(0, 0): 'v0 (ECO0)', (1, 0): 'v1 (ECO1)', (1, 1): 'v3 (ECO3)'}.get((rev1, rev2), 'rev1=%d rev2=%d' % (rev1, rev2))
    pk = {0: 'ESP32D0WDQ6', 1: 'ESP32D0WDQ5', 2: 'ESP32D2WDQ5', 3: 'ESP32-U4WDH / PICO-D2', 4: 'ESP32-PICO-D4', 5: 'ESP32-PICO-V3-02'}.get(pkg, 'package code %d' % pkg)
    mac_lo = int(hwi.get('efuse_rd1_mac_lo', '0'), 16)
    mac_hi = int(hwi.get('efuse_rd2_mac_hi', '0'), 16) & 0xFFFF
    print('chip: %s, silicon %s, APP CPU %s, PRID %s, MAC %02x:%02x:%02x:%02x:%02x:%02x' % (
        pk, rev, 'disabled' if w3 & 1 else 'enabled', hwi.get('prid', '?'),
        mac_hi >> 8, mac_hi & 255, mac_lo >> 24, (mac_lo >> 16) & 255, (mac_lo >> 8) & 255, mac_lo & 255))
    cc = int(hwi.get('dport_pro_cache_ctrl', '0'), 16)
    print('cache ctrl 0x%08x ctrl1 0x%08x; SPI1 ctrl 0x%s clock 0x%s; SPI0 ctrl 0x%s clock 0x%s' % (
        cc, int(hwi.get('dport_pro_cache_ctrl1', '0'), 16), hwi.get('spi1_ctrl', '0x0')[2:], hwi.get('spi1_clock', '0x0')[2:],
        hwi.get('spi0_ctrl', '0x0')[2:], hwi.get('spi0_clock', '0x0')[2:]))


def cache_geometry(c, mhz):
    """Line size, refill cycles, capacity and associativity from the HWC rows of one clock."""
    hit = c.get((mhz, 'stride_4'), (0, 0, 0))[2]
    out = {}
    cold = {int(k[1][7:]): v[1] for k, v in c.items() if k[0] == mhz and k[1].startswith('stride_')}
    if cold and hit:
        big = max(cold.values())
        line = next((s for s in sorted(cold) if cold[s] >= 0.97 * big), None)
        if line:
            out['cache_line'] = line
            out['refill_cycles'] = round(big - hit)
    cap = [(int(k[1].split('_')[2]) * 32, v[2]) for k, v in c.items() if k[0] == mhz and k[1].startswith('capacity_lines_')]
    fits = [n for n, w in sorted(cap) if hit and w <= hit + 0.5]
    if fits:
        out['cache_size'] = fits[-1] if fits[-1] & (fits[-1] - 1) == 0 else 1 << (fits[-1].bit_length() - 1)
    ways = 0
    for s in (16384, 8192, 4096, 2048):     # a spacing that is a multiple of the way size lands in one set
        ks = [k for k in range(1, 13) if (mhz, 'assoc_S%d_K%d' % (s, k)) in c]
        ok = [k for k in ks if c[(mhz, 'assoc_S%d_K%d' % (s, k))][2] <= hit + 0.5]
        if ok and len(ok) < len(ks):
            ways = max(ok)      # the largest spacing that still collides is a multiple of the way size
            break
    if ways:
        out['cache_ways'] = ways
    return out


def main(argv):
    args, model = [], None
    it = iter(argv)
    for a in it:
        if a == '--model':
            model = next(it)
        else:
            args.append(a)
    if not args:
        sys.exit(__doc__)
    b = parse(args[0])
    e = parse(args[1]) if len(args) > 1 else None
    if not b['HWT'] and not b['HWC']:
        sys.exit('no HWT/HWC lines in %s' % args[0])
    chip(b['HWI'])
    print('\n%-4s %-44s %9s %9s  %s' % ('MHz', 'test (cycles per op)', 'board', 'esp32emu', 'cost-table field / device'))
    for k in sorted(b['HWT']):
        ev = e['HWT'].get(k) if e else None
        print('%-4d %-44s %9.2f %9s  %s' % (k[0], k[1], b['HWT'][k], '' if ev is None else '%.2f' % ev, field_of(k[1])))
    print('\n%-4s %-26s %5s %10s %10s %10s %10s' % ('MHz', 'cache probe (cycles per access)', 'n', 'cold', 'warm', 'emu cold', 'emu warm'))
    for k in sorted(b['HWC']):
        n, cold, warm = b['HWC'][k]
        ec = e['HWC'].get(k) if e else None
        print('%-4d %-26s %5d %10.2f %10.2f %10s %10s' % (k[0], k[1], n, cold, warm, '' if ec is None else '%.2f' % ec[1], '' if ec is None else '%.2f' % ec[2]))
    print('\n%-4s %-14s %-12s %4s %20s  %s' % ('MHz', 'vector', 'busy', 'n', 'min/p50/p90/max/mean', 'esp32emu p50'))
    for k in sorted(b['HWQ']):
        v = b['HWQ'][k]
        ev = e['HWQ'].get(k) if e else None
        print('%-4d %-14s %-12s %4d %20s  %s' % (k[0], k[1], k[2], v[0], '/'.join(map(str, v[1:])), '' if ev is None else ev[2]))
    for r in b['HWK']:
        print('HWK', ' '.join(r))
    print('\nHWTEST25 (no cost-table field yet: SPI/I2S/DMA/TIMG/UART device timing, ROM calls); board | esp32emu')
    for tag in ('HWS', 'HWB', 'HWR', 'HWU', 'HWG'):
        for k in sorted(b['X'].get(tag, {})):
            ev = e['X'].get(tag, {}).get(k) if e else None
            print('%s %-4d %-44s %-28s | %s' % (tag, k[0], k[1], b['X'][tag][k], '' if ev is None else ev))
    derived = {}
    for mhz in sorted({k[0] for k in b['HWC']}):
        g = cache_geometry(b['HWC'], mhz)
        eg = cache_geometry(e['HWC'], mhz) if e else {}
        print('\ncache geometry at %d MHz from the board: %s%s' % (mhz, g, ('   esp32emu: %s' % eg) if e else ''))
        if mhz >= max(k[0] for k in b['HWC']):
            derived.update(g)
    mhz = max([k[0] for k in b['HWT']] or [0])
    se = b['HWT'].get((mhz, 'syscall_entry_to_vector'))
    sr = b['HWT'].get((mhz, 'syscall_roundtrip'))
    if se is not None:
        print('syscall: %.0f cycles to the vector (includes 1 memw + the first vector instruction), %.0f round trip' % (se, sr or 0))
    if model:
        derived.pop('refill_cycles', None)
        with open(model, 'w') as f:
            f.write('# esp32emu cycle model fields derived from %s by tools/esp32_hwtest24_report.py\n' % args[0])
            for k in sorted(derived):
                f.write('%s %d\n' % (k, derived[k]))
        print('wrote', model)


if __name__ == '__main__':
    main(sys.argv[1:])
