// Boots the tft scroller image in the emulator three ways and compares the rendered frame:
// original, original with a data sector destroyed, and the relocated image with the same sectors destroyed.
// Skipped when build/esp8266emu is missing.
import assert from 'node:assert/strict';
import { readFileSync, writeFileSync, existsSync, mkdtempSync, rmSync } from 'node:fs';
import { spawnSync } from 'node:child_process';
import { tmpdir } from 'node:os';
import { join } from 'node:path';
import { createRequire } from 'node:module';
const root = new URL('..', import.meta.url).pathname;
const emu = join(root, 'build/esp8266emu');
if (!existsSync(emu)) { console.log('relocate_boot: skipped (build/esp8266emu missing)'); process.exit(0); }
const { relocate } = createRequire(import.meta.url)(join(root, 'gui/relocate.js'));
const orig = new Uint8Array(readFileSync(join(root, 'examples/tft_scroller/tft_scroller_nosdk.bin')));
const bad = [0x59000];            // rodata; sectors holding code do not survive a plain move (see gui/relocate.js)
const tmp = mkdtempSync(join(tmpdir(), 'reloc-'));

function frame(name, img) {
  const bin = join(tmp, name + '.bin'), ppm = join(tmp, name + '.ppm');
  writeFileSync(bin, img);
  spawnSync(emu, ['--flash', bin, '--flash-size', '4194304', '--tft-controller', 'ili9341', '--st7735-size', '320x240', '--st7735-dc', '5',
    '--st7735-cs', '15', '--speed', '0', '--max-seconds', '4', '--quiet', '--st7735-out', ppm, '--no-stdin'], { timeout: 120000, stdio: 'ignore' });
  return existsSync(ppm) ? readFileSync(ppm) : Buffer.alloc(0);
}
const destroy = img => { const c = Uint8Array.from(img); for (const s of bad) c.fill(0xA5, s, s + 0x1000); return c; };

const ref = frame('orig', orig);
assert(ref.length > 1000, 'reference run produced no frame');
const broken = frame('broken', destroy(orig));
const r = relocate(orig, bad);
assert.equal(r.moves.length, 1); assert(r.moves.every(m => m.patched > 0));
const fixed = frame('relocated', destroy(r.image));
const same = Buffer.compare(ref, fixed) === 0, brokenSame = Buffer.compare(ref, broken) === 0;
// shift mode: the emulator's own code map (--exec-trace) drives the instruction fix-ups; the hole is 16 KiB so cache timing is unchanged
{
  const xt = join(tmp, 'x.txt'), binx = join(tmp, 'x.bin'); writeFileSync(binx, orig);
  spawnSync(emu, ['--flash', binx, '--flash-size', '4194304', '--tft-controller', 'ili9341', '--st7735-size', '320x240', '--st7735-dc', '5',
    '--st7735-cs', '15', '--speed', '0', '--max-seconds', '4', '--quiet', '--no-stdin', '--exec-trace', xt], { timeout: 120000, stdio: 'ignore' });
  const exec = readFileSync(xt, 'utf8').split(/\s+/).filter(Boolean).map(x => parseInt(x, 16));
  const { shift } = createRequire(import.meta.url)(join(root, 'gui/relocate.js'));
  const sbad = [0x59000];                       // const data the frame depends on
  const sr = shift(orig, sbad, { exec });
  const d2 = Uint8Array.from(sr.image); for (const s of sbad) d2.fill(0xA5, s, s + 0x1000);
  const sh = frame('shifted', d2), brokenFrame = frame('broken2', (() => { const c = Uint8Array.from(orig); c.fill(0xA5, 0x59000, 0x5a000); return c; })());
  console.log(`relocate_boot shift: destroyed sector ${Buffer.compare(ref, brokenFrame) === 0 ? 'identical (insensitive!)' : 'differs'}; shifted image ${Buffer.compare(ref, sh) === 0 ? 'identical' : 'DIFFERS'}`);
  assert(Buffer.compare(ref, sh) === 0, 'shifted image renders differently');
}
rmSync(tmp, { recursive: true, force: true });
console.log(`relocate_boot: original vs destroyed sectors: ${brokenSame ? 'identical (test is not sensitive!)' : 'differ'}; original vs relocated: ${same ? 'identical' : 'DIFFER'}`);
assert(!brokenSame, 'destroying the sectors changed nothing, pick other sectors');
assert(same, 'relocated image renders differently');
