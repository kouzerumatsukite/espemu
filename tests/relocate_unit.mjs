// Xtensa PC-relative decode/encode must round-trip on a real image, and a synthetic function move must keep working.
import assert from 'node:assert/strict';
import { readFileSync } from 'node:fs';
import { createRequire } from 'node:module';
const R = createRequire(import.meta.url)(new URL('../gui/relocate.js', import.meta.url).pathname);
const img = new Uint8Array(readFileSync(new URL('../examples/tft_scroller/tft_scroller_nosdk.bin', import.meta.url).pathname));
let n = 0;
for (let p = 0x10000; p < 0x30000;) {
  const ins = R.decode(img, p);
  if (ins.kind) { const c = Uint8Array.from(img); assert(R.encode(c, p, ins.kind, ins.target), `encode ${ins.kind} at ${p.toString(16)}`);
    assert.deepEqual(c.subarray(p, p + ins.len), img.subarray(p, p + ins.len), `${ins.kind} at ${p.toString(16)}`); n++; }
  p += ins.len;
}
// synthetic: a CALL0 and a J are re-aimed
const t = new Uint8Array(64).fill(0);
t[0] = 0x05; assert(R.encode(t, 0, 'call0', 16)); assert.equal(R.decode(t, 0).target, 16);
t[8] = 0x06; assert(R.encode(t, 8, 'j', 40)); assert.equal(R.decode(t, 8).target, 40);
assert(!R.encode(t, 0, 'l32r', 32), 'l32r is backward only');
console.log(`relocate_unit: ${n} PC-relative instructions round-trip`);
