import assert from 'node:assert/strict';
import { existsSync, readFileSync, readdirSync, statSync } from 'node:fs';
import path from 'node:path';
import { fileURLToPath, pathToFileURL } from 'node:url';
import vm from 'node:vm';

const site = path.resolve(process.argv[2] || 'build/site');
const fixture = 'examples/minespclone/minespclone_nosdk.bin';
const files = [
  'index.html', 'analyzer.html', 'flasher.html', 'wasm_worker.js', 'wasm_jit.js',
  'esp8266emu.js', 'esp8266emu.wasm', 'vkz.js', 'vkz_api.js',
  'esp32_worker.js', 'esp32/index.html', 'esp32/pkg/esp_emu.js',
  'esp32/pkg/esp_emu_bg.wasm', fixture
];
for (const rel of files) {
  const file = path.join(site, rel);
  assert(existsSync(file) && statSync(file).size > 0, 'Missing or empty site file: ' + rel);
}

// Validate every bundled WASM binary, including Espressif virtual parts.
function* binaries(dir) {
  for (const entry of readdirSync(dir, { withFileTypes: true })) {
    const file = path.join(dir, entry.name);
    if (entry.isDirectory()) yield* binaries(file);
    else if (entry.name.endsWith('.wasm')) yield file;
  }
}
const wasmFiles = [...binaries(site)];
for (const file of wasmFiles) {
  assert(WebAssembly.validate(readFileSync(file)), 'Invalid WASM: ' + path.relative(site, file));
}

// Run the actual packaged ESP8266 worker without a browser or network.
// Advance its timer manually so CI observes deterministic runtime slices.
const messages = [], timers = new Map();
let clock = 0, nextTimer = 0, worker;
const base = pathToFileURL(path.join(site, 'wasm_worker.js'));
function readAsset(url) {
  const file = fileURLToPath(new URL(url, base));
  assert(file.startsWith(site + path.sep), 'Asset outside site: ' + file);
  return readFileSync(file);
}
worker = vm.createContext({
  console, WebAssembly, TextDecoder, TextEncoder, URL, Response,
  location: base,
  performance: { now: () => clock },
  setTimeout: callback => { timers.set(++nextTimer, callback); return nextTimer; },
  clearTimeout: id => { timers.delete(id); },
  postMessage: message => { messages.push(message); },
  importScripts: (...urls) => {
    for (const url of urls) vm.runInContext(readAsset(url).toString('utf8'), worker, { filename: url });
  },
  fetch: async url => new Response(readAsset(url), { headers: { 'Content-Type': 'application/wasm' } })
});
worker.self = worker;

async function send(data) {
  const id = messages.length;
  await worker.onmessage({ data: { ...data, id } });
  const response = messages.find(m => m.type === 'res' && m.id === id);
  assert(response?.ok, response?.error || 'Worker did not respond to ' + data.type);
  return response.data;
}
vm.runInContext(readAsset(base).toString('utf8'), worker, { filename: 'wasm_worker.js' });
await send({ type: 'init' });
const firmware = Uint8Array.from(readAsset(fixture));
const boot = await send({ type: 'boot', name: path.basename(fixture), bytes: firmware });
assert(boot.flash_size >= firmware.length, 'Boot did not allocate flash for the example firmware');
for (let i = 0; i < 160 && !messages.some(m => m.ev?.t === 'console'); ++i) {
  const task = timers.entries().next();
  if (task.done) break;
  const [id, callback] = task.value;
  timers.delete(id);
  clock += 16;
  callback();
}
assert(messages.some(m => m.ev?.t === 'console'), 'Bundled firmware produced no UART output');
assert(!messages.some(m => m.ev?.t === 'halt'), 'ESP8266 worker halted during its smoke boot');
console.log(`PASS: packaged ESP8266 worker booted the Minespclone example; ${wasmFiles.length} WASM binaries validated`);

// Boot a compiler-free CALL0 guest; arm before its first timeslice. Reads do
// not count, and the next boot must see the retained two-byte program prefix.
const cutHex = readFileSync(new URL('./powercut_fixture.hex', import.meta.url), 'utf8')
  .split(/\r?\n/).filter(line => !line.startsWith('#')).join('');
const cutGuest = new Uint8Array(0x8000).fill(0xff);
cutGuest.set(Buffer.from(cutHex, 'hex'));
cutGuest.fill(0, 0x7000, 0x8000);
const start = messages.length;
await send({ type: 'boot', name: 'powercut.bin', bytes: cutGuest });
await send({ type: 'cmd', cmd: { cmd: 'powercut', mode: 'arm', operations: 1, bytes: 2 } });
assert(messages.slice(start).some(m => m.ev?.t === 'powercut' && m.ev?.state === 'armed'));
for (let i = 0; i < 16 && !messages.slice(start).some(m =>
     m.ev?.t === 'stages' && m.ev.list.some(s => s.boot === 2 && s.s === 'app')); ++i) {
  const task = timers.entries().next();
  if (task.done) break;
  const [id, callback] = task.value;
  timers.delete(id);
  clock += 16;
  callback();
}
const cutEvents = messages.slice(start).filter(m => m.ev?.t === 'powercut' && m.ev?.state === 'cut');
assert.equal(cutEvents.length, 1, 'Expected exactly one flash interruption');
assert.equal(cutEvents[0].ev.address, 0x6000);
assert.equal(cutEvents[0].ev.done, 2);
assert(messages.slice(start).some(m => m.ev?.t === 'stages' &&
  m.ev.list.some(s => s.s === 'rom' && s.boot === 2 && s.reason === 1)), 'Expected cold reboot');
assert(!messages.slice(start).some(m => m.ev?.t === 'halt'), 'Fault injection halted WASM');
const retained = new Uint8Array((await send({ type: 'get_flash' })).bytes);
assert.equal(Buffer.from(retained.slice(0x6000, 0x6004)).toString('hex'), '1122ffff');
assert(retained.slice(0x7000, 0x8000).every(b => b === 0), 'Later erase should not run');
await send({ type: 'cmd', cmd: { cmd: 'powercut', mode: 'arm', operations: 3, bytes: 'after' } });
await send({ type: 'cmd', cmd: { cmd: 'powercut', mode: 'off' } });
assert(messages.slice(start).some(m => m.ev?.t === 'powercut' && m.ev?.state === 'off'));
console.log('PASS: packaged ESP8266 worker retained torn NOR data after an injected cold reset');
