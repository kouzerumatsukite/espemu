#!/usr/bin/env python3
"""Turn a --line-profile dump into per-C-source-line counts.

  build/esp8266emu ... --line-profile run.txt          # run the firmware with counters on
  scripts/line_profile_src.py run.txt firmware.elf     # top source lines
  scripts/line_profile_src.py run.txt firmware.elf --annotate main.cpp

The ELF must have debug info (-g). Needs an addr2line that reads Xtensa ELF files
(xtensa-lx106-elf-addr2line from the PlatformIO toolchain, or llvm-addr2line).

Per source line:
  hits    how many times the line ran (the most-executed instruction of the line, like gcov)
  insns   instructions executed for the line (sum over its instructions)
  loads   data reads issued by the line's instructions
  stores  data writes issued by the line's instructions
  ldmiss  of those loads, how many read flash (PROGMEM/rodata) and missed the iCache, i.e. stalled on a refill
"""
import argparse
import collections
import os
import shutil
import subprocess
import sys

ADDR2LINE = ["xtensa-lx106-elf-addr2line", "xtensa-esp32-elf-addr2line", "llvm-addr2line", "addr2line"]


def find_addr2line(user):
    for c in ([user] if user else ADDR2LINE):
        if shutil.which(c):
            return c
    sys.exit("no addr2line found; pass --addr2line PATH")


def read_dump(path):
    rows = []
    with open(path) as f:
        for ln in f:
            if ln.startswith("#") or not ln.strip():
                continue
            p = ln.split()
            if len(p) < 10:
                sys.exit(f"{path}: old dump format (need columns: addr exec read write loads stores dhit dmiss imiss ldmiss); re-run the emulator")
            addr, ex, rd, wr, ld, st, dh, dm, im, lm = int(p[0], 16), *map(int, p[1:10])
            if ex or ld or st:
                rows.append((addr, ex, ld, st, lm))
    return rows


def resolve(a2l, elf, addrs):
    out = subprocess.run([a2l, "-e", elf], input="\n".join("0x%x" % a for a in addrs) + "\n",
                         capture_output=True, text=True, check=True).stdout.splitlines()
    res = []
    for s in out:
        f, _, l = s.rpartition(":")
        l = l.split()[0]  # drop "(discriminator N)"
        res.append((f, int(l)) if l.isdigit() and int(l) > 0 and not f.startswith("?") else None)
    return res


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("dump", help="file written by --line-profile")
    ap.add_argument("elf", help="firmware .elf built with -g")
    ap.add_argument("--top", type=int, default=30, help="rows to print (default 30)")
    ap.add_argument("--sort", choices=["hits", "insns", "loads", "stores", "ldmiss"], default="hits")
    ap.add_argument("--annotate", metavar="SRC", help="print this source file with the counts beside each line")
    ap.add_argument("--addr2line", help="addr2line program to use")
    a = ap.parse_args()

    rows = read_dump(a.dump)
    if not rows:
        sys.exit("no executed instructions in the dump (was the profiler on?)")
    locs = resolve(find_addr2line(a.addr2line), a.elf, [r[0] for r in rows])
    lines = collections.defaultdict(lambda: dict(hits=0, insns=0, loads=0, stores=0, ldmiss=0))
    for (addr, ex, ld, st, lm), loc in zip(rows, locs):
        if loc is None:
            continue
        d = lines[loc]
        d["hits"] = max(d["hits"], ex)
        d["insns"] += ex
        d["loads"] += ld
        d["stores"] += st
        d["ldmiss"] += lm

    if a.annotate:
        want = os.path.realpath(a.annotate)
        mine = {l: d for (f, l), d in lines.items() if os.path.realpath(f) == want or f.endswith(a.annotate)}
        if not mine:
            sys.exit(f"no counted lines in {a.annotate}; files seen: " + ", ".join(sorted({f for f, _ in lines})[:10]))
        print(f"{'hits':>12} {'loads':>12} {'stores':>12} {'ldmiss':>10}  source")
        with open(a.annotate, errors="replace") as f:
            for n, src in enumerate(f, 1):
                d = mine.get(n)
                cols = f"{d['hits']:>12} {d['loads']:>12} {d['stores']:>12} {d['ldmiss']:>10}" if d else " " * 49
                print(f"{cols}  {n:>4}| {src.rstrip()}")
        return

    print(f"{'hits':>12} {'insns':>12} {'loads':>12} {'stores':>12} {'ldmiss':>10}  file:line")
    for (f, l), d in sorted(lines.items(), key=lambda kv: -kv[1][a.sort])[:a.top]:
        print(f"{d['hits']:>12} {d['insns']:>12} {d['loads']:>12} {d['stores']:>12} {d['ldmiss']:>10}  {f}:{l}")


if __name__ == "__main__":
    main()
