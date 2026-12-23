#!/usr/bin/env python3
"""Runs tools/xzstub's flasher stub inside the emulator and flashes an LZMA stream through its UART.

  python3 tests/xzstub_emu.py [--emu build/esp8266emu] [--stub tools/xzstub/build] FILE...

For every FILE the script compresses it with `xz --format=lzma` (lc=3 lp=0 pb=2, 32 KiB dictionary), sends
XZ_BEGIN/XZ_DATA/XZ_END exactly as gui/flasher.html does, then compares the flash image the emulator
persisted with the expected contents.  It also checks the "unchanged sector" and "no erase needed" paths
by flashing the same file twice and by flashing a modified copy over it.
"""
import argparse, json, os, subprocess, sys, tempfile, zlib, struct, time

def slip(b):
    return b"\xc0" + b.replace(b"\xdb", b"\xdb\xdd").replace(b"\xc0", b"\xdb\xdc") + b"\xc0"

def cks(data):
    c = 0xEF
    for x in data: c ^= x
    return c

class Emu:
    def __init__(self, emu, flash, out):
        self.p = subprocess.Popen([emu, "--flash", flash, "--flash-size", "4194304", "--speed", "0",
                                   "--max-seconds", "3000", "--flash-latency", "off", "--flash-out", out, "--ram-fill", "random:7"],
                                  stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.DEVNULL, text=True, bufsize=1)
        self.rx = b""
        self.pace = 0.03
    def send(self, raw):
        # The emulated UART keeps at most ~1 KiB of pending host bytes, so feed it in small paced slices.
        for i in range(0, len(raw), 384):
            self.p.stdin.write("rx 0 %s\n" % raw[i:i+384].hex())
            self.p.stdin.flush()
            time.sleep(self.pace)
    def read_frame(self, timeout=120):
        t0 = time.time()
        while True:
            # SLIP frame in self.rx?
            s = self.rx.find(b"\xc0")
            if s >= 0:
                e = self.rx.find(b"\xc0", s + 1)
                if e > s + 1:
                    fr = self.rx[s+1:e]; self.rx = self.rx[e:]
                    return fr.replace(b"\xdb\xdc", b"\xc0").replace(b"\xdb\xdd", b"\xdb")
                if e == s + 1: self.rx = self.rx[e:]; continue
            line = self.p.stdout.readline()
            if not line: raise RuntimeError("emulator exited")
            if time.time() - t0 > timeout: raise RuntimeError("timeout")
            try: ev = json.loads(line)
            except ValueError: continue
            if ev.get("t") == "uart" and ev.get("u") == 0:
                self.rx += bytes.fromhex(ev["d"])
    def cmd(self, op, data=b"", chk=0):
        self.send(slip(struct.pack("<BBHI", 0, op, len(data), chk) + data))
        while True:
            fr = self.read_frame()
            if fr[:2] == bytes([1, op]):
                val = struct.unpack("<I", fr[4:8])[0]
                return val, fr[8:]
    def close(self):
        try: self.p.stdin.close()
        except Exception: pass
        try: self.p.wait(timeout=60)
        except Exception: self.p.kill()

def flash_lzma(emu, offset, data, lzma_bytes, block=1024):
    props = lzma_bytes[0]; stream = lzma_bytes[13:]
    val, body = emu.cmd(0xD8, struct.pack("<IIII", offset, len(data), len(stream), props | (15 << 8)))
    assert body[-2] == 0, "begin failed %r" % body
    for seq in range((len(stream) + block - 1) // block):
        chunk = stream[seq*block:(seq+1)*block]
        val, body = emu.cmd(0xD9, struct.pack("<I", seq) + chunk, cks(chunk))
        assert body[-2] == 0, "data failed seq %d %r" % (seq, body)
        if os.environ.get("XZ_VERBOSE"): print("block", seq, "of", (len(stream) + block - 1) // block, "%.1f" % time.time(), flush=True)
    val, body = emu.cmd(0xDA)
    assert body[-2] == 0, "end failed err=0x%x" % body[-1]
    return val

def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--emu", default="build/esp8266emu")
    ap.add_argument("--stub", default="tools/xzstub/build")
    ap.add_argument("files", nargs="+")
    a = ap.parse_args()
    img = open(os.path.join(a.stub, "stub.bin0x00000.bin"), "rb").read()
    with tempfile.TemporaryDirectory() as tmp:
        flash = bytearray(b"\xff" * (4 << 20)); flash[:len(img)] = img
        flash[0x20000:0x20000 + 0x1000] = bytes((i * 7) & 0xff for i in range(0x1000))     # junk to be erased
        fp, outp = os.path.join(tmp, "flash.bin"), os.path.join(tmp, "out.bin")
        open(fp, "wb").write(flash)
        emu = Emu(a.emu, fp, outp)
        try:
            fr = emu.read_frame()
            assert fr == b"OHAI", fr
            print("stub up: OHAI")
            val, body = emu.cmd(0x0F, struct.pack("<II", 921600, 74880))
            assert body[-2] == 0
            time.sleep(0.5)
            emu.pace = 0.01
            base = 0x20000
            for f in a.files:
                data = open(f, "rb").read()
                variants = [("fresh", data), ("same again", data)]
                mod = bytearray(data); 
                for i in range(100, len(mod), 5000): mod[i] ^= 0xFF
                variants.append(("modified", bytes(mod)))
                ones = bytes(len(data)); variants.append(("only clears bits", bytes(b & 0xF0 for b in mod)))
                for name, d in variants:
                    lz = subprocess.run(["xz", "--format=lzma", "--lzma1=preset=9e,dict=32KiB,lc=3,lp=0,pb=2", "-c"], input=d, stdout=subprocess.PIPE, check=True).stdout
                    t0 = time.time()
                    crc = flash_lzma(emu, base, d, lz)
                    ok = crc == zlib.crc32(d)
                    print("%-28s %-18s %7d -> %7d B  crc %s  (%.1fs wall)" % (os.path.basename(f), name, len(d), len(lz), "ok" if ok else "BAD", time.time() - t0))
                    if not ok: return 1
            emu.cmd(0x04, struct.pack("<I", 1))
        finally:
            emu.close()
        time.sleep(0.2)
        got = open(outp, "rb").read() if os.path.exists(outp) else b""
        last = variants[-1][1]
        if got[base:base + len(last)] != last:
            print("FLASH MISMATCH"); return 1
        tail = got[base + len(last):base + len(last) + 16]
        print("flash contents match; first byte after image: %s" % tail.hex())
    return 0

sys.exit(main())
