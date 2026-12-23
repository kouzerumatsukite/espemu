// The flasher page's shift pipeline in a real browser: ShiftTrace boots the image in the WASM emulator (wasm_worker.js), then
// FlashRelocate.shift builds the new image; the native emulator then renders it and the frame must match the original.
// Skipped without build/site (make wasm), playwright, or build/esp8266emu.
import assert from 'node:assert/strict';
import { readFileSync, writeFileSync, existsSync, mkdtempSync, rmSync } from 'node:fs';
import { spawnSync } from 'node:child_process';
import { createServer } from 'node:http';
import { tmpdir } from 'node:os';
import { join, extname } from 'node:path';
const root = new URL('..', import.meta.url).pathname, site = join(root, 'build/site'), emu = join(root, 'build/esp8266emu');
let chromium;
try { ({ chromium } = await import('playwright')); } catch (_) { try { ({ chromium } = (await import('node:module')).createRequire(import.meta.url)('playwright')); } catch (_) {} }
if (!existsSync(join(site, 'esp8266emu.js')) || !existsSync(emu) || !chromium) { console.log('shift_page: skipped (needs make wasm, build/esp8266emu and playwright)'); process.exit(0); }
const types = { '.html': 'text/html', '.js': 'text/javascript', '.wasm': 'application/wasm' };
const srv = createServer((q, r) => { const f = join(site, q.url.split('?')[0].replace(/^\/$/, '/flasher.html')); if (!existsSync(f)) { r.writeHead(404); r.end(); return; } r.writeHead(200, { 'content-type': types[extname(f)] || 'application/octet-stream' }); r.end(readFileSync(f)); }).listen(0);
const port = srv.address().port;
const orig = new Uint8Array(readFileSync(join(root, 'examples/tft_scroller/tft_scroller_nosdk.bin')));
const bad = 0x14000;                 // a sector of code
const browser = await chromium.launch({ args: ['--no-sandbox'] });
const page = await browser.newPage();
await page.goto(`http://127.0.0.1:${port}/flasher.html`);
const out = await page.evaluate(async ({ img, bad }) => {
  const image = Uint8Array.from(img);
  const tr = await ShiftTrace.run(image, 4);
  const rr = FlashRelocate.shift(image, [bad], { exec: tr.exec, execPrimary: tr.exec, objectStarts: tr.ptrs });
  return { n: tr.exec.length, p: tr.ptrs.length, image: Array.from(rr.image), warnings: rr.warnings };
}, { img: Array.from(orig), bad });
await browser.close(); srv.close();
console.log(`shift_page: ${out.n} instruction starts, ${out.p} loaded pointers; ${out.warnings.join(' | ').slice(0, 120)}`);
const tmp = mkdtempSync(join(tmpdir(), 'shiftpage-'));
function frame(name, img) {
  const bin = join(tmp, name + '.bin'), ppm = join(tmp, name + '.ppm'); writeFileSync(bin, img);
  spawnSync(emu, ['--flash', bin, '--flash-size', '4194304', '--tft-controller', 'ili9341', '--st7735-size', '320x240', '--st7735-dc', '5', '--st7735-cs', '15',
    '--speed', '0', '--max-seconds', '4', '--quiet', '--st7735-out', ppm, '--no-stdin', '--lax-flash-80', '--lax-hspi', '--lax-gpio16'], { timeout: 120000, stdio: 'ignore' });
  return existsSync(ppm) ? readFileSync(ppm) : Buffer.alloc(0);
}
const shifted = Uint8Array.from(out.image); shifted.fill(0xA5, bad, bad + 0x1000);
const ref = frame('o', orig), got = frame('s', shifted);
rmSync(tmp, { recursive: true, force: true });
assert(ref.length > 1000, 'no reference frame');
assert(Buffer.compare(ref, got) === 0, 'image shifted by the page pipeline renders differently');
console.log('shift_page: shifted image renders identically');
