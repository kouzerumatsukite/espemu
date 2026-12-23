// End-to-end test of the web flasher's xz path: the page's own flashSegmentXz() and the JS LZMA encoder
// talk SLIP to the xz stub (gui/xz_stub.js) running inside the emulator, then the persisted flash image is
// compared.  Needs build/esp8266emu (make); skipped when it is missing.
import assert from 'node:assert/strict';
import { readFileSync, writeFileSync, existsSync, mkdtempSync, rmSync } from 'node:fs';
import { spawn } from 'node:child_process';
import { tmpdir } from 'node:os';
import { join } from 'node:path';
import vm from 'node:vm';
import { createRequire } from 'node:module';

const root = new URL('..', import.meta.url).pathname;
const emuPath = join(root, 'build/esp8266emu');
if (!existsSync(emuPath)) { console.log('flasher_xz: skipped (build/esp8266emu missing)'); process.exit(0); }
const require = createRequire(import.meta.url);
const LzmaEnc = require(join(root, 'gui/lzma_enc.js'));
const XZ_STUB = vm.runInNewContext(readFileSync(join(root, 'gui/xz_stub.js'), 'utf8') + '\nXZ_STUB');

// ---- flash image that boots the stub: ESP8266 v1 image with the stub's text and data segments ----
function bootImage() {
  const b64 = s => Buffer.from(s, 'base64');
  const segs = [[XZ_STUB.textStart, b64(XZ_STUB.text)], [XZ_STUB.dataStart, b64(XZ_STUB.data)]];
  const parts = [Buffer.from([0xE9, segs.length, 0x02, 0x40]), Buffer.alloc(4)];
  parts[1].writeUInt32LE(XZ_STUB.entry);
  let sum = 0xEF;
  for (const [addr, data] of segs) {
    const h = Buffer.alloc(8); h.writeUInt32LE(addr); h.writeUInt32LE(data.length, 4);
    parts.push(h, data); for (const x of data) sum ^= x;
  }
  let img = Buffer.concat(parts);
  const pad = 15 - (img.length % 16);
  img = Buffer.concat([img, Buffer.alloc(pad), Buffer.from([sum])]);
  return img;
}

const tmp = mkdtempSync(join(tmpdir(), 'flasher_xz-'));
const flashFile = join(tmp, 'flash.bin'), outFile = join(tmp, 'out.bin');
const flash = Buffer.alloc(4 << 20, 0xFF); bootImage().copy(flash);
for (let i = 0; i < 0x1000; ++i) flash[0x20000 + i] = (i * 7) & 255;          // junk the stub must erase
writeFileSync(flashFile, flash);

const emu = spawn(emuPath, ['--flash', flashFile, '--flash-size', '4194304', '--speed', '0', '--max-seconds', '3000',
  '--flash-latency', 'off', '--flash-out', outFile], { stdio: ['pipe', 'pipe', 'ignore'] });
let rx = Buffer.alloc(0), waiter = null, lineBuf = '';
emu.stdout.on('data', chunk => {
  lineBuf += chunk.toString();
  let nl;
  while ((nl = lineBuf.indexOf('\n')) >= 0) {
    const line = lineBuf.slice(0, nl); lineBuf = lineBuf.slice(nl + 1);
    if (!line.startsWith('{"t":"uart"')) continue;
    const ev = JSON.parse(line);
    if (ev.u === 0) { rx = Buffer.concat([rx, Buffer.from(ev.d, 'hex')]); if (waiter) waiter(); }
  }
});
const sleep = ms => new Promise(r => setTimeout(r, ms));
let pace = 30;
async function send(buf) {                       // the emulated UART buffers ~1 KiB of host bytes: feed it in paced slices
  for (let i = 0; i < buf.length; i += 384) { emu.stdin.write('rx 0 ' + buf.subarray(i, i + 384).toString('hex') + '\n'); await sleep(pace); }
}
async function frame(timeoutMs) {
  const deadline = Date.now() + timeoutMs;
  for (;;) {
    const s = rx.indexOf(0xC0), e = s >= 0 ? rx.indexOf(0xC0, s + 1) : -1;
    if (s >= 0 && e > s + 1) {
      const raw = rx.subarray(s + 1, e); rx = rx.subarray(e);
      const out = []; for (let i = 0; i < raw.length; ++i) { if (raw[i] === 0xDB) { out.push(raw[++i] === 0xDC ? 0xC0 : 0xDB); } else out.push(raw[i]); }
      return Buffer.from(out);
    }
    if (e === s + 1 && s >= 0) { rx = rx.subarray(e); continue; }
    if (Date.now() > deadline) throw new Error('timeout waiting for the stub');
    await new Promise(r => { waiter = r; setTimeout(r, 50); });
  }
}
const slip = b => Buffer.concat([Buffer.from([0xC0]), ...[...b].map(x => x === 0xC0 ? Buffer.from([0xDB, 0xDC]) : x === 0xDB ? Buffer.from([0xDB, 0xDD]) : Buffer.from([x])), Buffer.from([0xC0])]);
const espChecksum = d => { let c = 0xEF; for (const x of d) c ^= x; return c; };
async function sendCommand(op, data = new Uint8Array(0), chk = 0, timeoutMs = 3000) {
  const h = Buffer.alloc(8); h[1] = op; h.writeUInt16LE(data.length, 2); h.writeUInt32LE(chk >>> 0, 4);
  await send(slip(Buffer.concat([h, Buffer.from(data)])));
  for (;;) {
    const f = await frame(Math.max(timeoutMs, 60000));
    if (f[0] !== 1 || f[1] !== op) continue;
    const body = f.subarray(8);
    if (body[body.length - 2] !== 0) throw new Error(`stub command 0x${op.toString(16)} failed (0x${body[body.length - 1].toString(16)})`);
    return { val: f.readUInt32LE(4), body };
  }
}

// ---- the page's own code under test ----
const html = readFileSync(join(root, 'gui/flasher.html'), 'utf8');
const src = html.slice(html.indexOf('  function crc32('), html.indexOf('  async function readReg('));
assert(src.includes('async function flashSegmentXz'));
const logs = [];
const ctx = {
  LzmaEnc, sendCommand, espChecksum, performance, setTimeout, Promise, Math, Uint8Array, DataView, Error,
  FLASH_WRITE_SIZE: 0x400, ESP_XZ_BEGIN: 0xD8, ESP_XZ_DATA: 0xD9, ESP_XZ_END: 0xDA,
  getPatchedData: seg => seg.data, setProgress() {}, log: m => logs.push(m),
};
vm.createContext(ctx);
vm.runInContext(src + '\nthis.flashSegmentXz = flashSegmentXz; this.crc32 = crc32;', ctx);

let failed = false;
try {
  const hello = await frame(30000);
  assert.equal(hello.toString(), 'OHAI');
  await sendCommand(0x0F, Buffer.from(new Uint8Array(new Uint32Array([921600, 74880]).buffer)));
  await sleep(500); pace = 10;

  const tft = new Uint8Array(readFileSync(join(root, 'examples/tft_scroller/tft_scroller_nosdk.bin')));
  const rand = new Uint8Array(5000); let x = 12345; for (let i = 0; i < rand.length; ++i) { x = (Math.imul(x, 1103515245) + 12345) >>> 0; rand[i] = x >>> 24; }
  const mixed = new Uint8Array(70000); mixed.set(tft.subarray(0, 30000)); mixed.fill(0xFF, 30000, 50000); mixed.set(rand, 50000);
  const odd = new Uint8Array(4093 + 4096).fill(0xFF); odd.set(rand.subarray(0, 100), 10);          // length not a multiple of 4
  const jobs = [['tft', 0x20000, tft], ['again', 0x20000, tft], ['mixed+FF run', 0x20000, mixed], ['odd length', 0x40000, odd],
                ['tiny', 0x50000, new Uint8Array([1, 2, 3, 4, 5])]];
  for (const [name, off, data] of jobs) {
    await ctx.flashSegmentXz({ name, offset: off, data }, 0, 100);
    console.log(`flasher_xz: ${name}: ${data.length} B ok`);
  }
  // wait for the emulator to persist, then compare
  emu.stdin.write('quit\n');
  await new Promise(r => emu.on('exit', r));
  const out = readFileSync(outFile);
  const expect = [[0x20000, mixed], [0x40000, odd], [0x50000, new Uint8Array([1, 2, 3, 4, 5])]];
  for (const [off, data] of expect) { const got = out.subarray(off, off + data.length); let i = 0; while (i < data.length && got[i] === data[i]) ++i; assert(i === data.length, `flash mismatch at 0x${(off + i).toString(16)} (index ${i}): got ${got[i]}, want ${data[i]}`); }
  console.log('flasher_xz: flash contents match');
} catch (e) {
  failed = true; console.error('flasher_xz FAILED:', e.message); console.error(logs.join('\n'));
} finally {
  try { emu.kill(); } catch (_) {}
  rmSync(tmp, { recursive: true, force: true });
}
process.exit(failed ? 1 : 0);
