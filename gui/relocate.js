// Moves the contents of known-bad flash sectors elsewhere and fixes up everything that refers to them.
//
// ESP8266 firmware reaches flash through the cache window: the byte at flash offset F is visible at 0x40200000 + F.
// For every bad sector this
//   * copies the data to free space behind the image and rewrites every aligned 32-bit word that points into the old
//     place (literal pools, pointer tables, initialised data), and
//   * for code, moves the whole functions (with their literal pools) that touch the sector, rewrites the PC-relative
//     instructions (CALL0, J, branches, L32R) of the moved code and of all code that refers to it, puts a J at the old
//     entry and a J after the copy for fall-through.
// Function boundaries come from the ELF symbol table when it is given (opts.funcs, see parseElfFunctions); otherwise
// they are guessed from the targets of CALL0 instructions in the image, which is much less reliable.
// Still a heuristic: sectors below 0x10000 are loaded into RAM by the boot ROM and cannot be moved this way; indirect
// control flow into the middle of a moved function, data read by offset (SPIRead: filesystems) and tables that straddle
// a sector boundary are not handled; a word that merely looks like a window address is patched too.
(function (root, factory) {
  if (typeof module === 'object' && module.exports) module.exports = factory();
  else root.FlashRelocate = factory();
})(typeof self !== 'undefined' ? self : this, function () {
  'use strict';
  const WINDOW = 0x40200000, WINDOW_SIZE = 0x100000, SECTOR = 0x1000, CODE_FROM = 0x10000;

  // ---- Xtensa LX106 decoding of the PC-relative instructions ----
  const sx = (v, bits) => (v << (32 - bits)) >> (32 - bits);
  // Returns { len, kind, target } where kind is null for instructions without a PC-relative operand.
  function decode(img, p) {
    const b0 = img[p], op0 = b0 & 15;
    if (op0 >= 8 && op0 <= 13) {                                   // 16-bit density instruction
      const w = b0 | (img[p + 1] << 8);
      if (op0 === 12 && ((w >> 7) & 1)) return { len: 2, kind: 'bzn', target: p + 4 + (((w >> 4) & 3) << 4 | ((w >> 12) & 15)) };
      return { len: 2, kind: null };
    }
    const w = b0 | (img[p + 1] << 8) | (img[p + 2] << 16);
    const n = (w >> 4) & 3;
    switch (op0) {
      case 1: return { len: 3, kind: 'l32r', target: ((p + 3) & ~3) + (((w >>> 8) | 0xFFFF0000) >> 0) * 4 };
      case 5: if (n === 0) return { len: 3, kind: 'call0', target: ((p & ~3) + 4) + sx(w >>> 6, 18) * 4 }; break;
      case 6:
        if (n === 0) return { len: 3, kind: 'j', target: p + 4 + sx(w >>> 6, 18) };
        if (n === 1) return { len: 3, kind: 'bz', target: p + 4 + sx(w >>> 12, 12) };
        if (n === 2) return { len: 3, kind: 'b8', target: p + 4 + sx(w >>> 16, 8) };
        if (((w >> 6) & 3) !== 0) return { len: 3, kind: 'b8', target: p + 4 + sx(w >>> 16, 8) };   // not ENTRY
        break;
      case 7: return { len: 3, kind: 'b8', target: p + 4 + sx(w >>> 16, 8) };
    }
    return { len: 3, kind: null };
  }
  // Re-encodes the instruction at p (of kind `ins.kind`) to reach `target`; false when it does not fit.
  function encode(img, p, kind, target) {
    if (kind === 'bzn') {
      const o = target - (p + 4); if (o < 0 || o > 63) return false;
      const w = img[p] | (img[p + 1] << 8), nw = (w & ~0xF030) | (((o >> 4) & 3) << 4) | ((o & 15) << 12);
      img[p] = nw & 255; img[p + 1] = nw >> 8; return true;
    }
    let w = img[p] | (img[p + 1] << 8) | (img[p + 2] << 16);
    if (kind === 'l32r') {
      const base = (p + 3) & ~3, d = target - base;
      if (d & 3 || d >= 0 || d < -0x40000) return false;
      w = (w & 0xFF) | (((d >> 2) + 0x10000) << 8);
    } else if (kind === 'call0') {
      const d = target - ((p & ~3) + 4);
      if (d & 3 || d < -0x80000 || d > 0x7FFFC) return false;
      w = (w & 0x3F) | (((d >> 2) & 0x3FFFF) << 6);
    } else if (kind === 'j') {
      const d = target - (p + 4); if (d < -0x20000 || d > 0x1FFFF) return false;
      w = (w & 0x3F) | ((d & 0x3FFFF) << 6);
    } else if (kind === 'bz') {
      const d = target - (p + 4); if (d < -2048 || d > 2047) return false;
      w = (w & 0xFFF) | ((d & 0xFFF) << 12);
    } else {
      const d = target - (p + 4); if (d < -128 || d > 127) return false;
      w = (w & 0xFFFF) | ((d & 0xFF) << 16);
    }
    img[p] = w & 255; img[p + 1] = (w >> 8) & 255; img[p + 2] = (w >> 16) & 255;
    return true;
  }

  // Function symbols (flash offsets) of an ELF32 file: [{ addr, size }].
  function parseElfFunctions(elf) {
    const dv = new DataView(elf.buffer, elf.byteOffset, elf.byteLength);
    if (elf.length < 52 || dv.getUint32(0, false) !== 0x7F454C46) throw new Error('not an ELF file');
    const shoff = dv.getUint32(0x20, true), shentsize = dv.getUint16(0x2E, true), shnum = dv.getUint16(0x30, true);
    const out = [];
    for (let i = 0; i < shnum; ++i) {
      const sh = shoff + i * shentsize;
      if (dv.getUint32(sh + 4, true) !== 2) continue;                      // SHT_SYMTAB
      const off = dv.getUint32(sh + 16, true), size = dv.getUint32(sh + 20, true), ent = dv.getUint32(sh + 36, true) || 16;
      for (let s = off; s + ent <= off + size; s += ent) {
        const value = dv.getUint32(s + 4, true), sz = dv.getUint32(s + 8, true), info = elf[s + 12];
        if (((info & 15) === 2 || (info & 15) === 1) && sz > 0 && value >= WINDOW && value < WINDOW + WINDOW_SIZE) out.push({ addr: value - WINDOW, size: sz, func: (info & 15) === 2 });
      }
    }
    out.sort((a, b) => a.addr - b.addr);
    return out.filter((f, i) => i === 0 || f.addr !== out[i - 1].addr);
  }

  // Code relocation is all-or-nothing: if any PC-relative instruction cannot be re-encoded (L32R only reaches backwards,
  // so a literal pool moved behind its users breaks them), the sector falls back to a plain data move.
  // Drops false code from a forced-branch --exec-trace: `pairs` is [[offset, predecessorPc]]. A first execution whose predecessor is
  // a return only counts when the instruction before it is a call (a real return address); a garbage return address does not.
  function filterExec(image, pairs) {
    const isRet = p => (image[p] === 0x80 && image[p + 1] === 0 && image[p + 2] === 0) || (image[p] === 0x0D && image[p + 1] === 0xF0);
    const isCall = o => {
      for (const len of [2, 3]) {
        const p = o - len; if (p < 0) continue;
        if (len === 3) { const k = decode(image, p); if (k.kind === 'call0' && k.len === 3) return true; if (image[p] === 0xC0 && image[p + 2] === 0 && (image[p + 1] >> 4) === 0) return true; }
        if (len === 2 && image[p] === 0xD0 && (image[p + 1] & 0xF0) === 0) return true;   // not used by lx106 code; harmless
      }
      return false;
    };
    const out = [];
    for (const [o, prev] of pairs) {
      const pp = prev - 0x40200000;
      if (pp >= 0 && pp < image.length && isRet(pp) && !isCall(o)) continue;
      out.push(o);
    }
    return out;
  }
  function relocate(image, bad, opts) {
    opts = opts || {};
    if (!opts.noCode) {
      const r = relocateImpl(image, bad, opts);
      if (!r.failed) return r;
      const d = relocateImpl(image, bad, Object.assign({}, opts, { noCode: true }));
      d.warnings.unshift(`code in the bad sector(s) could not be relocated (${r.failed} PC-relative instruction(s) would be out of range, e.g. literal pools shared with code before them); data was moved only, code in those sectors will not run.`);
      return d;
    }
    return relocateImpl(image, bad, opts);
  }
  function relocateImpl(image, bad, opts) {
    const warnings = [], moves = [];
    const badSet = new Set(bad.map(a => a & ~(SECTOR - 1)));
    const orig = image;
    const L = orig.length;
    let end = L;
    while (end > 0 && orig[end - 1] === 0xFF) end--;
    const isBadAt = a => badSet.has(a & ~(SECTOR - 1));

    const targets = [...badSet].filter(s => {
      if (s < CODE_FROM) { warnings.push(`0x${s.toString(16)}: below 0x10000 the image is loaded into RAM by the boot ROM; it cannot be relocated (sector 0 must be good).`); return false; }
      if (s >= L || orig.subarray(s, s + SECTOR).every(b => b === 0xFF)) { warnings.push(`0x${s.toString(16)}: holds only 0xFF, nothing to move.`); return false; }
      return true;
    }).sort((a, b) => a - b);
    if (!targets.length) return { image: Uint8Array.from(orig), moves, warnings };

    // ---- code layout: instruction sweep for literal pools and (without an ELF) function starts ----
    const codeLo = CODE_FROM, codeHi = end;
    const pool = new Set();                          // aligned addresses read by L32R
    const callTargets = new Set();
    function sweep(lo, hi, skip, visit) {
      for (let p = lo; p + 3 <= hi;) {
        if (skip && skip.has(p & ~3) && (p & 3) === 0) { p += 4; continue; }
        const ins = decode(orig, p);
        if (ins.kind) visit(p, ins);
        p += ins.len;
      }
    }
    let funcs = opts.funcs && opts.funcs.length ? opts.funcs.filter(f => f.func !== false).map(f => ({ addr: f.addr, size: f.size })) : null;
    const fromElf = !!funcs;
    if (!funcs) {
      sweep(codeLo, codeHi, null, (p, ins) => {
        if (ins.kind === 'l32r' && ins.target >= codeLo && ins.target < codeHi) pool.add(ins.target);
        if (ins.kind === 'call0' && ins.target >= codeLo && ins.target < codeHi && !(ins.target & 3)) callTargets.add(ins.target);
      });
      for (const e of opts.entries || []) if (e >= codeLo && e < codeHi) callTargets.add(e & ~1);   // CALLX0/JX targets seen by the emulator (--indirect-trace)
      const starts = [...callTargets].sort((a, b) => a - b);
      funcs = starts.map((s, i) => ({ addr: s, size: (i + 1 < starts.length ? starts[i + 1] : codeHi) - s }));
    }
    funcs = opts.noCode ? [] : funcs.filter(f => f.addr >= codeLo && f.addr < codeHi);
    // l32r targets (literal pools) tell where a function's pool starts: pull the unit start down to it
    const poolOf = new Map();
    for (const f of funcs) {
      sweep(f.addr, Math.min(f.addr + f.size, codeHi), pool, (p, ins) => {
        if (ins.kind === 'l32r') { if (ins.target < f.addr) poolOf.set(f, Math.min(poolOf.get(f) ?? f.addr, ins.target)); pool.add(ins.target); }
      });
    }
    const unitStart = funcs.map((f, i) => {
      let s = f.addr; const lo = poolOf.get(f);
      const prevEnd = i ? funcs[i - 1].addr + funcs[i - 1].size : codeLo;
      if (lo !== undefined && lo >= prevEnd - (fromElf ? 0 : 0)) s = lo & ~3;
      return s;
    });
    // units are [unitStart[i], unitEnd) where the end is the next unit's start
    const units = funcs.map((f, i) => ({ f, start: unitStart[i], end: i + 1 < funcs.length ? Math.min(unitStart[i + 1], unitStart[i] + 0x100000) : codeHi }));

    // ---- decide what moves ----
    const ranges = [];                                // { from, len, to, code }
    const covered = (a, b) => ranges.some(r => a < r.from + r.len && b > r.from);
    const execSectors = opts.exec ? new Set(opts.exec.map(a => a & ~(SECTOR - 1))) : null;   // sectors where the emulator saw code run
    for (const s of targets) {
      if (execSectors && !execSectors.has(s)) continue;                 // never executed: treat as data
      const hit = units.filter(u => u.start < s + SECTOR && u.end > s && (fromElf ? (u.f.addr < s + SECTOR && u.f.addr + u.f.size > s) || (u.start < s + SECTOR && u.end > s && false) : callTargets.has(u.f.addr) && u.f.addr < s + SECTOR && u.end > s));
      for (const u of hit) if (!covered(u.start, u.end)) ranges.push({ from: u.start, len: u.end - u.start, code: true });
    }
    // remaining parts of the bad sectors are data
    for (const s of targets) {
      let a = s;
      for (const r of ranges.filter(r => r.from < s + SECTOR && r.from + r.len > s).sort((x, y) => x.from - y.from)) {
        if (r.from > a) ranges.push({ from: a, len: r.from - a, code: false });
        a = Math.max(a, r.from + r.len);
      }
      if (a < s + SECTOR) ranges.push({ from: a, len: s + SECTOR - a, code: false });
    }
    // data parts that are only 0xFF need no move
    const todo = ranges.filter(r => r.code || !orig.subarray(r.from, r.from + r.len).every(b => b === 0xFF)).sort((a, b) => a.from - b.from);
    for (const r of ranges) if (!todo.includes(r)) warnings.push(`0x${r.from.toString(16)}: holds only 0xFF, nothing to move.`);

    // ---- destination space ----
    let next = Math.ceil(Math.max(end, opts.freeFrom || 0) / SECTOR) * SECTOR;
    for (const r of todo) {
      const need = (r.len + (r.code ? 8 : 0) + 3) & ~3;
      for (;;) {                                      // keep copies out of bad sectors
        let clash = false;
        for (let a = next & ~(SECTOR - 1); a < next + need; a += SECTOR) if (badSet.has(a)) { next = a + SECTOR; clash = true; break; }
        if (!clash) break;
      }
      r.to = next; r.copyLen = need; next += need;
      next = (next + 3) & ~3;
    }
    if (next > WINDOW_SIZE || (opts.limit && next > opts.limit)) {
      warnings.push('not enough free space inside the 1 MiB flash window for the relocated data.');
      return { image: Uint8Array.from(orig), moves: [], warnings };
    }

    const out = new Uint8Array(Math.max(L, Math.ceil(next / SECTOR) * SECTOR)).fill(0xFF);
    out.set(orig);
    const map = a => { for (const r of todo) if (a >= r.from && a < r.from + r.len) return r.to + (a - r.from); return a; };
    const inMoved = a => todo.some(r => a >= r.from && a < r.from + r.len);
    for (const r of todo) out.set(orig.subarray(r.from, r.from + r.len), r.to);

    // ---- pointers ----
    const counts = new Map(todo.map(r => [r, 0]));
    const dv = new DataView(out.buffer);
    for (let i = 0; i + 4 <= out.length; i += 4) {
      if (inMoved(i) && i < L) continue;                           // dead originals are not scanned (their copies are)
      const v = dv.getUint32(i, true);
      if (v < WINDOW || v >= WINDOW + WINDOW_SIZE) continue;
      const a = v - WINDOW, r = todo.find(r => a >= r.from && a < r.from + r.len);
      if (!r) continue;
      dv.setUint32(i, (WINDOW + r.to + (a - r.from)) >>> 0, true);
      counts.set(r, counts.get(r) + 1);
    }

    // ---- PC-relative instructions: every one whose own place or target moved ----
    let fixed = 0, failed = 0;
    const scan = fromElf ? funcs.map(f => [f.addr, f.addr + f.size]) : units.map(u => [u.f.addr, u.end]);
    const anyCode = todo.some(r => r.code);
    if (anyCode && opts.exec) {                       // exact: only instructions the emulator saw executing
      for (const p of opts.exec) {
        const ins = decode(orig, p);
        if (!ins.kind) continue;
        const p2 = map(p), t2 = map(ins.target);
        if (p2 === p && t2 === ins.target) continue;
        if (encode(out, p2, ins.kind, t2)) fixed++; else { failed++; if (failed <= 8) warnings.push(`0x${p.toString(16)}: ${ins.kind} cannot reach its target after the move (out of range).`); }
      }
    }
    if (anyCode && !opts.exec) for (const [lo, hi] of scan) {
      for (let p = lo; p + 3 <= hi;) {
        if (!fromElf && pool.has(p) ) { p += 4; continue; }
        const ins = decode(orig, p);
        if (ins.kind) {
          const p2 = map(p), t2 = map(ins.target);
          const pMoved = p2 !== p, tMoved = t2 !== ins.target;
          if ((pMoved || tMoved) && (fromElf || pMoved || tMoved)) {
            if (encode(out, p2, ins.kind, t2)) fixed++; else { failed++; if (failed <= 8) warnings.push(`0x${p.toString(16)}: ${ins.kind} cannot reach its target after the move (out of range).`); }
          }
        }
        p += ins.len;
      }
    }
    // fall-through: a J after each moved code copy, a J at the old entry (only where the old place is still good)
    for (const r of todo) {
      if (!r.code) continue;
      encode_j(out, r.to + r.len, map(r.from + r.len));
      if (!isBadAt(r.from) && !isBadAt(r.from + 2)) encode_j(out, r.from, r.to);
    }
    function encode_j(img, p, target) {
      img[p] = 0x06; img[p + 1] = 0; img[p + 2] = 0;                // J with offset 0, then set the real one
      if (!encode(img, p, 'j', target)) warnings.push(`0x${p.toString(16)}: fall-through jump out of range.`);
    }
    // the bad sectors themselves are never written
    for (const s of targets) out.fill(0xFF, s, s + SECTOR);
    for (const r of todo) {
      if (r.code && !isBadAt(r.from)) { /* old entry keeps its J */ }
      moves.push({ from: r.from, to: r.to, len: r.len, code: r.code, patched: counts.get(r) });
      if (!r.code && !counts.get(r)) warnings.push(`0x${r.from.toString(16)}: copied to 0x${r.to.toString(16)} but no pointer to it was found (a filesystem or data read by offset?).`);
    }
    if (todo.some(r => r.code)) warnings.push(`${fixed} PC-relative instruction(s) rewritten${failed ? `, ${failed} could not be` : ''}${fromElf ? '' : '; function boundaries were guessed (no ELF), give the .elf for a reliable result'}.`);
    // bad-sector bytes that belong to moved code must not stay in the image
    for (const r of todo) if (isBadAt(r.from)) out.fill(0xFF, r.from, Math.min(r.from + r.len, r.from + (SECTOR - (r.from & (SECTOR - 1)))));
    for (const s of targets) out.fill(0xFF, s, s + SECTOR);
    return { image: out, moves, warnings, failed };
  }
  // Shift mode: instead of moving the contents of a bad sector away, insert an unused sector there and move everything behind it
  // up by one sector (per bad sector). The order of all code and data is unchanged, so literal pools stay in front of their users and
  // only instructions that span a hole need a new offset; pointers to anything behind a hole move by 4 KiB.
  function shift(image, bad, opts) {
    opts = opts || {};
    const warnings = [];
    const L = image.length;
    const holes = [...new Set(bad.map(a => a & ~(SECTOR - 1)))].filter(s => {
      if (s < CODE_FROM) { warnings.push(`0x${s.toString(16)}: below 0x10000 the image is loaded into RAM by the boot ROM; it cannot be shifted (sector 0 must be good).`); return false; }
      return s < L;
    }).sort((a, b) => a - b);
    if (!holes.length) return { image: Uint8Array.from(image), moves: [], warnings, failed: 0 };
    // Where each hole starts: at the beginning of the object (function, table) that may straddle the bad sector, so that nothing
    // is cut in two. Object starts are guessed from pointer targets and CALL0/J targets; without a candidate the sector start is used.
    const cand = new Set();
    if (!opts.objectStarts) for (let i = 0; i + 4 <= L; i += 4) { const v = new DataView(image.buffer, image.byteOffset, image.byteLength).getUint32(i, true); if (v >= WINDOW && v < WINDOW + L && !((v - WINDOW) & 3)) cand.add(v - WINDOW); }
    if (!opts.objectStarts) for (const p of opts.exec || []) { const ins = decode(image, p); if (ins.kind === 'call0' && ins.target < L) cand.add(ins.target); }
    for (const e of opts.entries || []) cand.add(e & ~3);
    for (const e of opts.objectStarts || []) cand.add(e);          // base pointers the program was seen loading (--flash-read-trace)
    const sorted = [...cand].sort((a, b) => a - b);
    // Holes are a multiple of 16 KiB by default: the flash cache maps 16 KiB per way, so everything behind a hole keeps its cache sets
    // and the program's timing, which matters (a moved image otherwise animates differently). opts.align = 4 keeps the hole minimal.
    const align = opts.align === undefined ? 0x4000 : opts.align;
    const hl = [];                                   // {at, size} in original coordinates
    let floor = CODE_FROM;
    for (const h of holes) {
      let at = h;
      if (opts.objects) {                         // exact object bounds (ELF symbols): start at the first object that reaches into the sector,
        for (const o of opts.objects) {           // and at the literal pool of such a function
          if (o.addr < h && o.addr + o.size > h && o.addr >= floor) {
            at = Math.min(at, o.addr);
            if (o.func) for (let p = o.addr; p + 3 <= o.addr + o.size;) { const i = decode(image, p); if (i.kind === 'l32r' && i.target >= floor && i.target < at) at = i.target & ~3; p += i.len; }
          }
        }
      } else if (opts.guessStarts || opts.objectStarts) { for (let k = sorted.length - 1; k >= 0; k--) if (sorted[k] <= h) { if (sorted[k] >= floor && sorted[k] > h - (opts.maxBack || 0x40000)) at = sorted[k]; break; } }
      at &= ~3;
      if (opts.exec && at !== h) {                // a function's literals sit in front of it: pull the hole start down to them
        const ins = (opts.exec || []).map(p => [p, decode(image, p)]).filter(([p, i]) => i.kind === 'l32r' && p >= at && p < h + SECTOR);
        for (let again = true; again;) { again = false; for (const [p, i] of ins) if (i.target < at && i.target >= floor && i.target > at - 0x4000) { at = i.target & ~3; again = true; } }
      }
      hl.push({ at, size: align ? Math.ceil((h + SECTOR - at) / align) * align : (h + SECTOR - at + 3) & ~3, early: at !== h });
      floor = h + SECTOR;
    }
    const na = a => { let n = 0; for (const x of hl) if (a >= x.at) n += x.size; return a + n; };
    const total = hl.reduce((t, x) => t + x.size, 0);
    const out = new Uint8Array(L + total).fill(0xFF);
    let prev = 0;
    for (const x of hl) { out.set(image.subarray(prev, x.at), na(prev)); prev = x.at; }
    out.set(image.subarray(prev, L), na(prev));
    // an object may start in the middle of a word: its first bytes share that word with the end of the previous object, so the word stays at the old place too
    for (const x of hl) if (x.early) out.set(image.subarray(x.at, x.at + 4), x.at);
    // pointers into the cache window
    const dv = new DataView(out.buffer), src = new DataView(image.buffer, image.byteOffset, image.byteLength);
    let ptrs = 0;
    for (let i = 0; i + 4 <= L; i += 4) {          // from 0: the RAM data segments in the first 64 KiB hold flash pointers too
      const v = src.getUint32(i, true);
      if (v < WINDOW || v >= WINDOW + L) continue;
      const a = v - WINDOW, b = na(a);
      if (b !== a) { dv.setUint32(na(i), (WINDOW + b) >>> 0, true); ptrs++; }
    }
    // PC-relative instructions whose source and target are on different sides of a hole
    let fixed = 0, failed = 0;
    const starts = opts.exec && opts.exec.length ? opts.exec : null;
    const visit = p => {
      if (p < CODE_FROM || p + 3 > L) return 0;
      const ins = decode(image, p);
      if (!ins.kind || ins.target < 0 || ins.target >= L) return ins.len;
      const p2 = na(p), t2 = na(ins.target);
      if (p2 - p !== t2 - ins.target) {
        if (encode(out, p2, ins.kind, t2)) fixed++; else { failed++; if (failed <= 8) warnings.push(`0x${p.toString(16)}: ${ins.kind} cannot span the inserted sector (out of range).`); }
      }
      return ins.len;
    };
    if (starts) {
      // forced-branch runs can start "instructions" in the middle of real ones: drop a start that lies inside another start's bytes
      const interior = new Set(), prim = new Set(opts.execPrimary || []);
      const mark = p => { const l = decode(image, p).len; for (let k = 1; k < l; k++) interior.add(p + k); };
      for (const p of prim) mark(p);                       // starts seen in the ordinary run win over forced-branch ones
      const rest = starts.filter(p => !prim.has(p) && !interior.has(p));
      for (const p of rest) mark(p);
      for (const p of starts) if (prim.has(p) || !interior.has(p)) visit(p);
    }
    else if (opts.objects) {                          // ELF: decode only inside function symbols, skipping their literal pools
      for (const o of opts.objects) {
        if (!o.func) continue;
        const end = Math.min(o.addr + o.size, L), pool = new Set();
        for (let p = o.addr; p + 3 <= end;) { const i = decode(image, p); if (i.kind === 'l32r') pool.add(i.target); p += i.len; }
        for (let p = o.addr; p + 3 <= end;) { if (pool.has(p) && !(p & 3)) { p += 4; continue; } p += visit(p) || decode(image, p).len; }
      }
    } else {
      let end = L; while (end > 0 && image[end - 1] === 0xFF) end--;
      const pool = new Set();
      for (let p = CODE_FROM; p + 3 <= end;) { const i = decode(image, p); if (i.kind === 'l32r') pool.add(i.target); p += i.len; }
      for (let p = CODE_FROM; p + 3 <= end;) { if (pool.has(p)) { p += 4; continue; } p += visit(p) || decode(image, p).len; }
      warnings.push('no executed-code map (--exec): instructions were found by sweeping the image, which can misread data.');
    }
    warnings.push(`${holes.length} hole(s) of ${hl.map(x => '0x' + x.size.toString(16)).join(', ')} byte(s) inserted at ${hl.map(x => '0x' + x.at.toString(16)).join(', ')}, ${ptrs} pointer(s) and ${fixed} instruction(s) adjusted${failed ? `, ${failed} could not be` : ''}. Anything that reads flash by absolute offset (file systems, OTA slots, SPIRead) is not adjusted.`);
    return { image: out, moves: holes.map((h, k) => ({ from: h, to: na(h), shifted: true, holeAt: hl[k].at, holeSize: hl[k].size })), warnings, failed };
  }
  return { relocate, shift, filterExec, parseElfFunctions, decode, encode, WINDOW, SECTOR };
});
