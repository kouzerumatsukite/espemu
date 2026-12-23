// Moves the contents of known-bad flash sectors elsewhere and re-points the firmware at them.
//
// ESP8266 firmware reads const data (strings, PROGMEM tables, rodata) through the flash cache window: the word at
// flash offset F is visible at 0x40200000 + F, and the code reaches it through 32-bit literals (L32R pools) and
// pointer tables.  For every bad sector this copies the 4 KiB to a free sector and rewrites every aligned 32-bit
// word of the image that points into the old sector so that it points at the copy.  It is a heuristic:
//   * a word that merely looks like such an address is patched too (rare: 0x402xxxxx constants);
//   * code that runs from the bad sector, objects that straddle a sector boundary, addresses built at run time
//     and data read through SPIRead (filesystems, EEPROM emulation) are not handled;
//   * sectors below 0x10000 are loaded into RAM by the boot ROM and cannot be moved this way.
// Free sectors start behind the last non-0xFF data of the image and stay inside the 1 MiB window.
(function (root, factory) {
  if (typeof module === 'object' && module.exports) module.exports = factory();
  else root.FlashRelocate = factory();
})(typeof self !== 'undefined' ? self : this, function () {
  'use strict';
  const WINDOW = 0x40200000, WINDOW_SIZE = 0x100000, SECTOR = 0x1000;

  // image: Uint8Array laid out as flash contents from offset 0.  bad: sector start offsets.
  // opts.freeFrom: first flash offset the copies may use (default: end of the image's data, rounded up).
  function relocate(image, bad, opts) {
    opts = opts || {};
    const warnings = [], moves = [];
    const badSet = new Set(bad.map(a => a & ~(SECTOR - 1)));
    let end = image.length;
    while (end > 0 && image[end - 1] === 0xFF) end--;
    let next = opts.freeFrom !== undefined ? opts.freeFrom : Math.ceil(end / SECTOR) * SECTOR;
    next = Math.ceil(next / SECTOR) * SECTOR;

    const work = [];                                  // sectors to move: { from, to }
    for (const from of [...badSet].sort((a, b) => a - b)) {
      if (from < 0x10000) { warnings.push(`0x${from.toString(16)}: below 0x10000 the image is loaded into RAM by the boot ROM; it cannot be relocated (sector 0 must be good).`); continue; }
      if (from >= image.length || image.subarray(from, from + SECTOR).every(b => b === 0xFF)) { warnings.push(`0x${from.toString(16)}: holds only 0xFF, nothing to move.`); continue; }
      while (badSet.has(next)) next += SECTOR;
      if (next + SECTOR > WINDOW_SIZE || (opts.limit && next + SECTOR > opts.limit)) { warnings.push(`0x${from.toString(16)}: no free sector left inside the 1 MiB flash window.`); continue; }
      work.push({ from, to: next });
      next += SECTOR;
    }
    if (!work.length) return { image: Uint8Array.from(image), moves, warnings };

    const outLen = Math.max(image.length, work[work.length - 1].to + SECTOR, ...work.map(w => w.to + SECTOR));
    const out = new Uint8Array(outLen).fill(0xFF);
    out.set(image);
    for (const w of work) out.set(image.subarray(w.from, w.from + SECTOR), w.to);

    const map = new Map(work.map(w => [w.from >>> 12, w]));
    const counts = new Map(work.map(w => [w.from, 0]));
    const dv = new DataView(out.buffer);
    for (let i = 0; i + 4 <= out.length; i += 4) {
      if (badSet.has(i & ~(SECTOR - 1)) && map.has(i >>> 12)) continue;             // the dead original is not scanned
      const v = dv.getUint32(i, true);
      if (v < WINDOW || v >= WINDOW + WINDOW_SIZE) continue;
      const w = map.get((v - WINDOW) >>> 12);
      if (!w) continue;
      dv.setUint32(i, (WINDOW + w.to + ((v - WINDOW) & (SECTOR - 1))) >>> 0, true);
      counts.set(w.from, counts.get(w.from) + 1);
    }
    for (const w of work) {
      const n = counts.get(w.from);
      moves.push({ from: w.from, to: w.to, patched: n });
      if (!n) warnings.push(`0x${w.from.toString(16)}: copied to 0x${w.to.toString(16)} but no pointer to it was found (code, a filesystem or data read by offset?).`);
    }
    // Nothing is ever left pointing at a bad sector, but the original's bytes stay in the image: blank them so
    // the flasher does not try to write them.
    for (const w of work) out.fill(0xFF, w.from, w.from + SECTOR);
    return { image: out, moves, warnings };
  }
  return { relocate, WINDOW, SECTOR };
});
