// The web flasher's LZMA encoder must produce streams that stock `xz` decodes bit for bit.
// Skipped when the xz tool is missing.  No browser or npm dependencies.
import assert from 'node:assert/strict';
import { readFileSync, existsSync } from 'node:fs';
import { spawnSync } from 'node:child_process';
import { createRequire } from 'node:module';
const require = createRequire(import.meta.url);
const LzmaEnc = require('../gui/lzma_enc.js');

if (spawnSync('xz', ['--version']).status !== 0) { console.log('lzma_enc: skipped (no xz)'); process.exit(0); }
function lcg(n, seed) { const a = new Uint8Array(n); let x = seed; for (let i = 0; i < n; ++i) { x = (Math.imul(x, 1103515245) + 12345) >>> 0; a[i] = x >>> 24; } return a; }
const cases = [['empty-ish', new Uint8Array([7])], ['zeros', new Uint8Array(100000)], ['ff', new Uint8Array(70000).fill(0xFF)],
  ['random', lcg(30000, 1)], ['text', new TextEncoder().encode('esp8266 '.repeat(5000) + 'flasher '.repeat(300))]];
const mix = new Uint8Array(200000); mix.set(lcg(50000, 2), 0); mix.set(lcg(50000, 2), 90000); mix.fill(0xFF, 150000);       // far repeat: distance 90000 is beyond the window
cases.push(['mixed', mix]);
for (const f of ['examples/tft_scroller/tft_scroller_nosdk.bin']) if (existsSync(new URL('../' + f, import.meta.url))) cases.push([f, new Uint8Array(readFileSync(new URL('../' + f, import.meta.url)))]);
for (const [name, data] of cases) {
  const file = LzmaEnc.toLzmaFile(data);
  const r = spawnSync('xz', ['-dc', '--format=lzma'], { input: file, maxBuffer: 1 << 28 });
  assert.equal(r.status, 0, `${name}: xz rejected the stream: ${r.stderr}`);
  assert(Buffer.compare(r.stdout, Buffer.from(data)) === 0, `${name}: xz output differs`);
  console.log(`lzma_enc: ${name}: ${data.length} -> ${file.length - 13} B, xz decodes it`);
}
