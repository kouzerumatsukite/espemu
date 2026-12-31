#!/usr/bin/env python3
"""Line up hwtest_cycles output from a board and from esp32emu, and derive a cycle model.

usage: esp32_cycle_compare.py BOARD.log [EMU.log] [--model OUT.txt]

Both logs are the serial output of examples/esp32/hwtest_cycles ("HWT <mhz> <name> <x100> <raw>").
Prints board vs emulator cycles per operation for every test and clock. With --model, writes an
esp32emu --cycle-model file whose values come from the board's 240 MHz pass (fields the tests do
not cover keep their defaults). Standard library only.
"""
import re
import sys

LINE = re.compile(r'HWT (\d+) (\w+) (\d+) (\d+)')


def parse(path):
    res = {}
    for ln in open(path, errors='replace'):
        m = LINE.search(ln)
        if m:
            res[(int(m.group(1)), m.group(2))] = int(m.group(3)) / 100.0
    return res


def lat_from_chain(x):
    # 8 dependent ops then the closing nop.n: per op = 1 + 7 * (lat - 1) / 8
    return max(1, round(1 + (x - 1) * 8 / 7))


def derive(b, mhz, apb=80):
    g = lambda n: b.get((mhz, n))
    m = {}
    if g('load_use') is not None: m['load_lat'] = max(1, round(g('load_use') - 1))
    if g('mull_dep') is not None: m['mul_lat'] = lat_from_chain(g('mull_dep'))
    if g('muluh_dep') is not None: m['mulh_lat'] = lat_from_chain(g('muluh_dep'))
    if g('quou_small') is not None: m['div_cycles'] = max(1, round(g('quou_small')))
    if g('fadd_dep') is not None: m['fp_lat'] = lat_from_chain(g('fadd_dep'))
    if g('lsi_use') is not None: m['fp_load_lat'] = max(1, round(g('lsi_use') - 1))
    if g('br_taken') is not None: m['taken_branch'] = max(0, round(g('br_taken') - 1))
    if g('jump') is not None: m['jump'] = max(0, round(g('jump') - 1))
    if g('call8_retw') is not None and g('call0_ret') is not None:
        jx = max(0, round((g('call0_ret') - 2) / 2))
        m['jumpx'] = jx
        m['call'] = max(0, round(g('call0_ret') - 2 - jx))
        m['callx'] = m['call']
        m['entry'] = max(0, round(g('call8_retw') - 3 - m['call'] - jx))
    if g('iram_load') is not None: m['iram_load'] = max(0, round(g('iram_load') - 2))
    if g('dport_read') is not None: m['dport_load'] = max(0, round(g('dport_read') - 2))
    if g('gpio_read') is not None: m['periph_load_apb'] = max(0, round((g('gpio_read') - 2) * apb / mhz))
    if g('gpio_write') is not None: m['periph_store_apb'] = max(0, round(g('gpio_write') * apb / mhz))
    if g('s32c1i') is not None: m['s32c1i'] = max(0, round(g('s32c1i') - 1))
    return m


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
    board = parse(args[0])
    emu = parse(args[1]) if len(args) > 1 else {}
    if not board:
        sys.exit('no HWT lines in %s' % args[0])
    print('%-5s %-14s %9s %9s %7s' % ('MHz', 'test', 'board', 'esp32emu', 'diff'))
    for key in sorted(board):
        e = emu.get(key)
        d = '' if e is None else '%+.2f' % (e - board[key])
        print('%-5d %-14s %9.2f %9s %7s' % (key[0], key[1], board[key], '' if e is None else '%.2f' % e, d))
    if model:
        # One pass per clock: the 80 MHz values are plain names, the 240 MHz ones carry an @240 suffix, so the two never mix.
        clocks = sorted({k[0] for k in board})
        lo = clocks[0]
        with open(model, 'w') as f:
            f.write('# esp32emu cycle model derived from %s by tools/esp32_cycle_compare.py (%s MHz passes)\n' % (args[0], '/'.join(map(str, clocks))))
            n = 0
            for mhz in clocks:
                m = derive(board, mhz)
                for k in sorted(m):
                    f.write('%-18s %d\n' % (k if mhz == lo else '%s@%d' % (k, mhz), m[k]))
                    n += 1
        print('wrote %s (%d fields)' % (model, n))


if __name__ == '__main__':
    main(sys.argv[1:])
