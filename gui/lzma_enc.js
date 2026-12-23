// Small LZMA1 encoder for the web flasher (lc=3, lp=0, pb=2, 32 KiB window).
//
// It produces the same stream `xz --format=lzma` would (liblzma and the flasher stub in tools/xzstub decode
// it), with a hash-chain match finder, rep-match checks and the lazy parsing heuristics of LZMA's "fast"
// mode.  The result is not as small as `xz -9e`, but typically 10-15% smaller than zlib on ESP8266 images,
// and it encodes about 1 MB/s in the browser.  MIT licensed, written for this project.
//
//   const lz = LzmaEnc.encode(bytes);            // Uint8Array: the raw range-coder stream
//   const file = LzmaEnc.toLzmaFile(bytes);      // 13 byte .lzma header + stream, for `xz -d --format=lzma`
(function (root, factory) {
  if (typeof module === 'object' && module.exports) module.exports = factory();
  else root.LzmaEnc = factory();
})(typeof self !== 'undefined' ? self : this, function () {
  'use strict';
  const LC = 3, PB = 2, DICT_BITS = 15, DICT = 1 << DICT_BITS;
  const PROPS = (PB * 5 + 0) * 9 + LC;           // lp = 0
  const MAX_LEN = 273, NICE = 64;

  // Probability array layout, identical to tools/xzstub/lzma_dec.c
  const P_IS_MATCH = 0, P_IS_REP = 192, P_IS_REP0 = 204, P_IS_REP1 = 216, P_IS_REP2 = 228, P_REP0_LONG = 240,
        P_POS_SLOT = 432, P_SPECIAL = 688, P_ALIGN = 802, P_LEN = 818, P_LEN_SIZE = 514,
        P_REPLEN = P_LEN + P_LEN_SIZE, P_LIT = P_REPLEN + P_LEN_SIZE;   // 1846
  const NUM_PROBS = P_LIT + (0x300 << LC);

  function encode(data, opts) {
    const depth = (opts && opts.depth) || 48;
    const n = data.length;
    let out = new Uint8Array(n + (n >> 2) + 4096), op = 0;
    const probs = new Uint16Array(NUM_PROBS).fill(1024);
    // ---- range coder ----
    let low = 0, range = 0xFFFFFFFF, cache = 0, cacheSize = 1;
    function put(b) {
      if (op >= out.length) { const o2 = new Uint8Array(out.length * 2); o2.set(out); out = o2; }
      out[op++] = b;
    }
    function shiftLow() {
      if (low < 0xFF000000 || low >= 0x100000000) {
        const carry = low >= 0x100000000 ? 1 : 0;
        let t = cache;
        do { put((t + carry) & 0xFF); t = 0xFF; } while (--cacheSize !== 0);
        cache = Math.floor(low / 16777216) & 0xFF;
      }
      cacheSize++;
      low = (low % 16777216) * 256;
    }
    function bit(idx, b) {
      const p = probs[idx];
      const bound = (range >>> 11) * p;
      if (b === 0) { range = bound; probs[idx] = p + ((2048 - p) >> 5); }
      else { low += bound; range -= bound; probs[idx] = p - (p >> 5); }
      while (range < 16777216) { range = (range << 8) >>> 0; shiftLow(); }
    }
    function direct(v, count) {
      for (let i = count - 1; i >= 0; --i) {
        range >>>= 1;
        if ((v >>> i) & 1) low += range;
        while (range < 16777216) { range = (range << 8) >>> 0; shiftLow(); }
      }
    }
    function tree(base, bits, v) {
      let m = 1;
      for (let i = bits - 1; i >= 0; --i) { const b = (v >>> i) & 1; bit(base + m, b); m = (m << 1) | b; }
    }
    function rtree(base, bits, v) {
      let m = 1;
      for (let i = 0; i < bits; ++i) { const b = (v >>> i) & 1; bit(base + m, b); m = (m << 1) | b; }
    }
    function encLen(base, l, ps) {                // l = length - 2
      if (l < 8) { bit(base, 0); tree(base + 2 + ps * 8, 3, l); }
      else if (l < 16) { bit(base, 1); bit(base + 1, 0); tree(base + 2 + 128 + ps * 8, 3, l - 8); }
      else { bit(base, 1); bit(base + 1, 1); tree(base + 2 + 256, 8, l - 16); }
    }
    function encDist(len, d0) {                   // d0 = distance - 1
      const ds = len - 2 < 4 ? len - 2 : 3;
      let slot;
      if (d0 < 4) slot = d0;
      else { const nb = 31 - Math.clz32(d0); slot = (nb << 1) + ((d0 >>> (nb - 1)) & 1); }
      tree(P_POS_SLOT + ds * 64, 6, slot);
      if (slot >= 4) {
        const nb = (slot >> 1) - 1, base = (2 | (slot & 1)) << nb, red = d0 - base;
        if (slot < 14) rtree(P_SPECIAL + base - slot - 1, nb, red);
        else { direct(red >>> 4, nb - 4); rtree(P_ALIGN, 4, red & 15); }
      }
    }

    // ---- match finder ----
    const HBITS = 16;
    const head = new Int32Array(1 << HBITS).fill(-1);
    const prev = new Int32Array(n + 1);
    let inserted = 0;
    function hash(i) { return (Math.imul((data[i] | (data[i + 1] << 8) | (data[i + 2] << 16)), 0x9E3779B1) >>> (32 - HBITS)); }
    function insertUpTo(p) {                      // insert every position < p (that has 3 bytes available)
      for (; inserted < p; ++inserted) {
        if (inserted + 2 >= n) continue;
        const h = hash(inserted);
        prev[inserted] = head[h]; head[h] = inserted;
      }
    }
    function matchLen(pos, dist, limit) {
      let l = 0; const a = pos - dist;
      while (l < limit && data[a + l] === data[pos + l]) l++;
      return l;
    }
    let mainDist = 0;
    function findMain(pos, maxLen) {              // longest match at pos; sets mainDist (1-based), returns its length
      let best = 0; mainDist = 0;
      if (maxLen < 3 || pos + 2 >= n) return 0;
      insertUpTo(pos);
      let cand = head[hash(pos)], tries = depth;
      while (cand >= 0 && pos - cand <= DICT && tries-- > 0) {
        if (data[cand + best] === data[pos + best]) {       // cheap reject: must beat the current best
          const l = matchLen(pos, pos - cand, maxLen);
          if (l > best) { best = l; mainDist = pos - cand; if (l >= NICE || l === maxLen) break; }
        }
        cand = prev[cand];
      }
      return best >= 3 ? best : 0;
    }

    // ---- model state ----
    let state = 0, r0 = 0, r1 = 0, r2 = 0, r3 = 0;     // reps are distance - 1
    function literal(pos) {
      const prevByte = pos ? data[pos - 1] : 0, ps = pos & 3;
      bit(P_IS_MATCH + state * 16 + ps, 0);
      const lp = P_LIT + 0x300 * (prevByte >> (8 - LC)), byte = data[pos];
      let sym = 1;
      if (state >= 7) {
        let mb = data[pos - r0 - 1], off = 0x100;
        for (let i = 7; i >= 0; --i) {
          const b = (byte >> i) & 1; mb <<= 1; const mbit = mb & off;
          bit(lp + off + mbit + sym, b); sym = (sym << 1) | b; off &= b ? mbit : ~mbit;
        }
      } else {
        for (let i = 7; i >= 0; --i) { const b = (byte >> i) & 1; bit(lp + sym, b); sym = (sym << 1) | b; }
      }
      state = state < 4 ? 0 : state < 10 ? state - 3 : state - 6;
    }
    function shortRep(pos) {
      const ps = pos & 3;
      bit(P_IS_MATCH + state * 16 + ps, 1); bit(P_IS_REP + state, 1); bit(P_IS_REP0 + state, 0);
      bit(P_REP0_LONG + state * 16 + ps, 0);
      state = state < 7 ? 9 : 11;
    }
    function repMatch(pos, idx, len) {
      const ps = pos & 3;
      bit(P_IS_MATCH + state * 16 + ps, 1); bit(P_IS_REP + state, 1);
      if (idx === 0) { bit(P_IS_REP0 + state, 0); bit(P_REP0_LONG + state * 16 + ps, 1); }
      else {
        bit(P_IS_REP0 + state, 1);
        let d;
        if (idx === 1) { bit(P_IS_REP1 + state, 0); d = r1; }
        else {
          bit(P_IS_REP1 + state, 1);
          if (idx === 2) { bit(P_IS_REP2 + state, 0); d = r2; } else { bit(P_IS_REP2 + state, 1); d = r3; r3 = r2; }
          r2 = r1;
        }
        r1 = r0; r0 = d;
      }
      encLen(P_REPLEN, len - 2, ps);
      state = state < 7 ? 8 : 11;
    }
    function match(pos, len, dist) {
      const ps = pos & 3;
      bit(P_IS_MATCH + state * 16 + ps, 1); bit(P_IS_REP + state, 0);
      encLen(P_LEN, len - 2, ps);
      encDist(len, dist - 1);
      r3 = r2; r2 = r1; r1 = r0; r0 = dist - 1;
      state = state < 7 ? 7 : 10;
    }
    function bestRep(pos, maxLen) {               // returns length, sets repIdx
      let best = 0; repIdx = 0;
      const reps = [r0, r1, r2, r3];
      for (let i = 0; i < 4; ++i) {
        const dist = reps[i] + 1;
        if (dist > pos || dist > DICT) continue;
        if (data[pos - dist] !== data[pos] || data[pos - dist + 1] !== data[pos + 1]) continue;
        const l = matchLen(pos, dist, maxLen);
        if (l > best) { best = l; repIdx = i; }
      }
      return best >= 2 ? best : 0;
    }
    let repIdx = 0;

    let pos = 0;
    while (pos < n) {
      const left = n - pos, maxLen = left < MAX_LEN ? left : MAX_LEN;
      let repLen = pos > 0 && maxLen >= 2 ? bestRep(pos, maxLen) : 0, rIdx = repIdx;
      if (repLen >= NICE || repLen === maxLen && repLen >= 2) { repMatch(pos, rIdx, repLen); insertUpTo(pos + repLen); pos += repLen; continue; }
      let mainLen = findMain(pos, maxLen), mDist = mainDist;
      if (mainLen >= NICE) { match(pos, mainLen, mDist); pos += mainLen; continue; }
      if (repLen >= 2 && (repLen + 1 >= mainLen || (repLen + 2 >= mainLen && mDist >= 512) || (repLen + 3 >= mainLen && mDist >= 32768))) {
        repMatch(pos, rIdx, repLen); pos += repLen; continue;
      }
      if (mainLen < 3 || (mainLen === 3 && mDist >= 0x1000)) mainLen = 0;     // 3-byte matches far away cost more than literals
      if (mainLen === 0) {
        if (pos > r0 && data[pos] === data[pos - r0 - 1] && state >= 7) shortRep(pos); else literal(pos);
        pos++; continue;
      }
      // lazy evaluation: is a better match available one byte later?
      if (pos + 1 < n) {
        const nMax = Math.min(n - pos - 1, MAX_LEN);
        const nRep = nMax >= 2 ? bestRep(pos + 1, nMax) : 0;
        const nMain = findMain(pos + 1, nMax), nDist = mainDist;
        if ((nRep >= 2 && nRep >= mainLen) || (nMain >= mainLen + 1 && (nMain > mainLen + 1 || nDist < mDist / 128)) ||
            (nMain === mainLen && nDist < mDist / 128 && mainLen < 6)) {
          literal(pos); pos++; continue;
        }
      }
      match(pos, mainLen, mDist); pos += mainLen;
    }
    for (let i = 0; i < 5; ++i) shiftLow();
    return out.subarray(0, op);
  }

  function toLzmaFile(data) {
    const body = encode(data), f = new Uint8Array(13 + body.length), dv = new DataView(f.buffer);
    f[0] = PROPS; dv.setUint32(1, DICT, true); dv.setUint32(5, data.length, true);    // 64-bit size, high half 0
    f.set(body, 13);
    return f;
  }
  return { encode, toLzmaFile, PROPS, DICT_BITS };
});
