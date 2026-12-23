try { importScripts('wasm_jit.js'); } catch (_) {}
'use strict';

// Web Worker hosting the Emscripten-compiled esp8266emu WASM core.
// Works on static hosts (GitHub Pages, local HTTP server) with zero COOP/COEP
// or SharedArrayBuffer requirements.

let modPromise = null;
let M = null;
let jit = null;
let jitMode = 0;
let running = false;
let loopTimer = null;
let curSpeed = 1.0;
let lastWall = 0;
let lastPinsFlush = 0;
let pendingPins = null;
let edgeCounts = new Array(17).fill(0);
let stages = [];
let lastImage = null;
let dbgPaused = false;

const GENERIC_PROFILE = {
  name: 'generic',
  title: 'Generic ESP8266',
  kind: 'generic',
  gangs: [],
  status_led: null,
  status_led_active_low: true
};

function emit(ev) {
  self.postMessage({ type: 'ev', ev });
}

function hexToLatin1(hex) {
  let out = '';
  for (let i = 0; i + 1 < hex.length; i += 2) {
    out += String.fromCharCode(parseInt(hex.slice(i, i + 2), 16));
  }
  return out;
}

function textToHex(text) {
  let hex = '';
  for (let i = 0; i < text.length; i++) {
    const b = text.charCodeAt(i) & 0xff;
    hex += (b < 16 ? '0' : '') + b.toString(16);
  }
  return hex;
}

async function sha256Hex(bytes) {
  try {
    if (self.crypto && self.crypto.subtle) {
      const digest = await self.crypto.subtle.digest('SHA-256', bytes);
      return Array.from(new Uint8Array(digest), b => b.toString(16).padStart(2, '0')).join('');
    }
  } catch (_) {}
  // Lightweight deterministic fallback hash if crypto.subtle is unavailable (e.g., plain HTTP non-localhost).
  let h1 = 0x811c9dc5, h2 = 0x9e3779b9;
  for (let i = 0; i < bytes.length; i++) {
    h1 = Math.imul(h1 ^ bytes[i], 0x01000193) >>> 0;
    h2 = Math.imul(h2 ^ bytes[i], 0x85ebca6b) >>> 0;
  }
  return h1.toString(16).padStart(8, '0') + h2.toString(16).padStart(8, '0') +
    bytes.length.toString(16).padStart(8, '0') + '00000000';
}

function flushPins(force) {
  if (!pendingPins) return;
  const now = performance.now();
  if (!force && now - lastPinsFlush < 20) return;
  emit(pendingPins);
  pendingPins = null;
  lastPinsFlush = now;
}

function handleEmuLine(line) {
  if (!line || line[0] !== '{') return;
  let e;
  try {
    e = JSON.parse(line);
  } catch (_) {
    return;
  }
  const t = e.t;
  if (t === 'uart') {
    const u = (e.u | 0) & 1;
    const w = e.w == null ? 1 : e.w;
    const text = hexToLatin1(e.d || '');
    if (text) {
      const parts = text.split(/(?<=\n)/);
      for (const piece of parts) {
        if (piece) emit({ t: 'console', u, w, text: piece });
      }
    }
  } else if (t === 'pins') {
    pendingPins = e;
    flushPins(false);
  } else if (t === 'edges') {
    if (Array.isArray(e.e)) {
      for (const item of e.e) {
        const pin = item[1] | 0;
        if (pin >= 0 && pin < 17) edgeCounts[pin]++;
      }
      emit({ t: 'edges', e: e.e, dropped: e.dropped || 0, counts: edgeCounts.slice() });
    }
  } else if (t === 'stage') {
    stages.push(e);
    if (stages.length > 40) stages = stages.slice(-40);
    emit({ t: 'stages', list: stages.slice() });
  } else if (t === 'stat' || t === 'disp' || t === 'buzz' || t === 'la' || t === 'extgpio' || t === 'prof' || t === 'dbg' || t === 'halt' || t === 'powercut') {
    if (t === 'dbg') dbgPaused = !!e.paused;
    emit(e);
  } else if (t === 'log') {
    if (!e.m || !e.m.includes('romfunc')) emit(e);
  }
}

function ensureModule() {
  if (modPromise) return modPromise;
  modPromise = (async () => {
    try {
      importScripts('./esp8266emu.js');
    } catch (err) {
      throw new Error('Failed to load esp8266emu.js (WASM build missing?): ' + err.message);
    }
    if (typeof createEsp8266Emu !== 'function') {
      throw new Error('createEsp8266Emu factory not found in esp8266emu.js');
    }
    M = await createEsp8266Emu({
      print: handleEmuLine,
      printErr: txt => {
        if (txt && !txt.includes('romfunc')) emit({ t: 'log', m: 'wasm: ' + txt });
      }
    });
    return M;
  })();
  return modPromise;
}

// Zero-delay MessageChannel yield avoids the browser's 4 ms setTimeout clamp at max speed.
const yieldChannel = typeof MessageChannel !== 'undefined' ? new MessageChannel() : null;
let yieldQueued = false;
if (yieldChannel) {
  yieldChannel.port1.onmessage = () => {
    yieldQueued = false;
    stepTick();
  };
}

function stopLoop() {
  running = false;
  if (loopTimer !== null) {
    clearTimeout(loopTimer);
    loopTimer = null;
  }
}

function scheduleNext(delayMs) {
  if (!running) return;
  if (delayMs <= 0 && yieldChannel) {
    if (!yieldQueued) {
      yieldQueued = true;
      yieldChannel.port2.postMessage(null);
    }
    return;
  }
  loopTimer = setTimeout(stepTick, Math.max(0, delayMs));
}

function stepTick() {
  loopTimer = null;
  if (!running || !M) return;

  if (dbgPaused) {
    lastWall = performance.now();
    scheduleNext(50);
    return;
  }

  const now = performance.now();
  let rc = 0;
  let nextDelay = 16;

  try {
    if (curSpeed <= 0) {
      // Max speed: fill a 10 ms wall-time budget per yield so WASM stays saturated without starving input.
      const deadline = now + 10;
      do {
        rc = M._wasm_step(8);
      } while (rc === 0 && !dbgPaused && performance.now() < deadline);
      nextDelay = dbgPaused ? 50 : 0;
    } else {
      const elapsed = Math.min(80, Math.max(4, now - lastWall));
      const slices = Math.max(1, Math.min(64, Math.round(elapsed * curSpeed)));
      rc = M._wasm_step(slices);
      nextDelay = dbgPaused ? 50 : 12;
    }
  } catch (err) {
    stopLoop();
    emit({ t: 'halt', m: 'WASM runtime error: ' + err.message });
    return;
  }
  lastWall = performance.now();
  flushPins(false);

  if (rc === 1 || rc === 2) {
    flushPins(true);
    stopLoop();
    if (rc === 2) emit({ t: 'stopped' });
    return;
  }
  scheduleNext(nextDelay);
}

function startLoop() {
  stopLoop();
  running = true;
  lastWall = performance.now();
  scheduleNext(0);
}

function sendCCommand(line) {
  if (!M || !line) return;
  const len = M.lengthBytesUTF8(line) + 1;
  const ptr = M._malloc(len);
  if (!ptr) return;
  try {
    M.stringToUTF8(line, ptr, len);
    M._wasm_cmd(ptr);
  } finally {
    M._free(ptr);
  }
  flushPins(true);
}

async function bootFirmware(bytes, name, flashBytes) {
  const mod = await ensureModule();
  stopLoop();
  dbgPaused = false;

  const binArr = bytes instanceof Uint8Array ? bytes : new Uint8Array(bytes);
  const flArr = flashBytes ? (flashBytes instanceof Uint8Array ? flashBytes : new Uint8Array(flashBytes)) : null;
  const bootBuf = (flArr && flArr.length >= 16 && flArr[0] === 0xe9) ? flArr : binArr;

  if (bootBuf.length < 16 || bootBuf[0] !== 0xe9) {
    throw new Error('Not a valid ESP8266 image (expected magic byte 0xE9 at offset 0).');
  }

  lastImage = { bytes: binArr, name: name || 'firmware.bin', flashBytes: flArr };
  edgeCounts = new Array(17).fill(0);
  stages = [];
  pendingPins = null;

  const sha = await sha256Hex(binArr);
  const ptr = mod._malloc(bootBuf.length);
  if (!ptr) throw new Error('WASM out of memory allocating firmware buffer');

  let rc = -1;
  try {
    mod.HEAPU8.set(bootBuf, ptr);
    emit({ t: 'clear' });
    rc = mod._wasm_boot_mem(ptr, bootBuf.length, flArr ? flArr.length : 0);
  } finally {
    mod._free(ptr);
  }

  if (rc !== 0) {
    throw new Error('Firmware boot failed (code ' + rc + ')');
  }

  if (typeof XtensaWasmJit === 'function' && mod._wasm_jit_get_info) {
    const infoPtr = mod._wasm_jit_get_info();
    const mem = mod.wasmMemory || (mod.asm && mod.asm.memory) || null;
    if (mem) {
      jit = new XtensaWasmJit(mem, infoPtr, { wasmTable: mod.wasmTable || null });
      jit.setMode(jitMode);
      if (mod._wasm_jit_set_enabled) mod._wasm_jit_set_enabled(jitMode);
      globalThis.__xtensaWasmJitExec = (pc, budget) => jit ? jit.exec(pc, budget) : 0;
    }
  }
  const flashSize = mod._wasm_flash_size();
  emit({
    t: 'image',
    name: lastImage.name,
    size: binArr.length,
    sha,
    flash_size: flashSize,
    has_elf: false,
    flash_persisted: !!flArr,
    net: false
  });
  emit({ t: 'profile', ...GENERIC_PROFILE });
  emit({ t: 'stages', list: stages.slice() });

  if (curSpeed !== 1.0) {
    sendCCommand('speed ' + curSpeed);
  }
  flushPins(true);
  startLoop();
  return { ok: true, name: lastImage.name, sha, flash_size: flashSize };
}

async function handleCmd(c) {
  if (!c || !c.cmd) return { ok: true };
  const op = c.cmd;

  if (op === 'profile') {
    emit({ t: 'profile', ...GENERIC_PROFILE });
    return { ok: true };
  }
  if (op === 'erase') {
    if (!lastImage) throw new Error('No firmware loaded');
    return await bootFirmware(lastImage.bytes, lastImage.name, null);
  }
  if (!M) return { ok: true };

  switch (op) {
    case 'pin':
      sendCCommand(`in ${c.pin | 0} ${c.level | 0}`);
      break;
    case 'reset':
      sendCCommand('reset');
      if (!running && lastImage) startLoop();
      break;
    case 'power':
      sendCCommand('power');
      if (!running && lastImage) startLoop();
      break;
    case 'powercut': {
      if (c.mode === 'off' || c.mode === 'status') sendCCommand('powercut ' + c.mode);
      else if (c.mode === 'arm' && Number.isInteger(c.operations) && c.operations >= 1 &&
               c.operations <= 0xFFFFFFFF && (c.bytes === 'after' ||
               (Number.isInteger(c.bytes) && c.bytes >= 0 && c.bytes <= 0xFFFFFFFF))) {
        sendCCommand(`powercut ${c.operations} ${c.bytes}`);
      } else throw new Error('Invalid power-cut operation count or byte limit');
      break;
    }
    case 'speed': {
      const v = Number(c.value);
      curSpeed = Number.isFinite(v) && v >= 0 ? Math.min(4, v) : 1.0;
      sendCCommand('speed ' + curSpeed);
      break;
    }
    case 'rx': {
      const hex = c.hex ? String(c.hex).replace(/[^0-9a-fA-F]/g, '') : textToHex(String(c.text || ''));
      if (hex) sendCCommand('rx 0 ' + hex);
      break;
    }
    case 'prof': {
      const sub = String(c.sub || 'cpu');
      const arg = c.arg == null ? (c.on ? '1' : '0') : String(c.arg);
      sendCCommand(`prof ${sub} ${arg}`);
      break;
    }
    case 'dbg': {
      const sub = String(c.sub || '');
      if (sub === 'pause') {
        dbgPaused = !!c.on;
        sendCCommand(`dbg pause ${c.on ? 1 : 0}`);
        if (!dbgPaused && running) {
          if (loopTimer !== null) { clearTimeout(loopTimer); loopTimer = null; }
          scheduleNext(0);
        }
      } else if (sub === 'step') {
        const n = Math.max(1, Math.min(100000, (c.count | 0) || 1));
        sendCCommand(`dbg step ${n}`);
        if (M && M._wasm_step) M._wasm_step(1);
      } else if (sub === 'bp') {
        const act = String(c.act || '');
        if (act === 'clear') sendCCommand('dbg bp clear');
        else if (act === 'add' || act === 'del' || act === 'toggle') {
          sendCCommand(`dbg bp ${act} ${(Number(c.addr) >>> 0).toString(16)}`);
        }
      } else if (sub === 'dis') sendCCommand(`dbg dis ${(Number(c.addr) >>> 0).toString(16)}`);
      else if (sub === 'follow') sendCCommand(`dbg follow ${c.on ? 1 : 0}`);
      else if (sub === 'mem') sendCCommand(`dbg mem ${(Number(c.addr) >>> 0).toString(16)}`);
      else if (sub === 'poke') sendCCommand(`dbg poke ${(Number(c.addr) >>> 0).toString(16)} ${(Number(c.val) & 0xff).toString(16)}`);
      else if (sub === 'stack') sendCCommand(`dbg stack ${c.off | 0}`);
      else if (sub === 'snap') sendCCommand('dbg snap');
      break;
    }
    case 'sym': {
      const sub = String(c.sub || '');
      if (sub === 'clear') sendCCommand('symclear');
      else if (sub === 'done') sendCCommand('symdone');
      else if (sub === 'batch' && Array.isArray(c.items)) {
        const parts = [];
        for (const it of c.items) {
          const addr = (Number(it[0]) >>> 0).toString(16);
          const nm = String(it[1] || '').replace(/[\r\n;]+/g, '_').slice(0, 47).trim();
          if (nm) parts.push(`${addr} ${nm}`);
        }
        if (parts.length) sendCCommand('symbatch ' + parts.join(';'));
      }
      break;
    }
    case 'jit': {
      if (c.sub === 'flush') {
        if (jit) jit.flush();
      } else if (c.sub === 'stats') {
        postMessage({ type: 'ev', ev: { t: 'jit', enabled: !!(jit && jit.enabled), stats: jit ? jit.stats : null } });
      } else {
        jitMode = (c.mode != null) ? (c.mode | 0) : (c.on ? 1 : 0);
        if (jit) {
          jit.setMode(jitMode);
          if (M && M._wasm_jit_set_enabled) M._wasm_jit_set_enabled(jitMode);
        }
        postMessage({ type: 'ev', ev: { t: 'jit', mode: jitMode, enabled: jitMode !== 0, stats: jit ? jit.stats : null } });
      }
      break;
    }
    case 'watch': {
      sendCCommand(`watch ${String(c.sub || 'pins')} ${c.on ? 1 : 0}`);
      break;
    }
    case 'st7735': {
      const ctrlIdx = c.controller === 'st7789' ? 1 : (c.controller === 'ili9341' ? 2 : (c.controller === 'ili9488' ? 3 : (c.controller === 'gc9a01' ? 4 : (c.controller === 'st7796' ? 5 : 0))));
      sendCCommand(
        `st7735 ${c.enabled ? 1 : 0} ${c.bus | 0} ${c.dc | 0} ${c.cs | 0} ` +
        `${c.mosi == null ? 13 : (c.mosi | 0)} ${c.sck == null ? 14 : (c.sck | 0)} ` +
        `${c.w | 0} ${c.h | 0} ${c.rot | 0} ` +
        `${ctrlIdx} ${c.xOff | 0} ${c.yOff | 0} ${c.bgr ? 1 : 0} ${c.inv ? 1 : 0} ` +
        `${c.winFixed ? 1 : 0} ${(c.flip | 0) & 3} ${c.bl == null ? -1 : (c.bl | 0)} ${c.blLow ? 1 : 0} ${c.gramW | 0} ${c.gramH | 0} ` +
        `${(c.gramInit || 'auto') === 'auto' ? (c.winFixed ? 1 : 0) : (c.gramInit === 'random' ? 1 : 0)} ${c.gramSeed == null ? 0x7F7135 : (c.gramSeed >>> 0)}`
      );
      break;
    }
    case 'ssd1306': {
      const addr = (c.addr == null ? 0x3c : (c.addr | 0)).toString(16);
      const sCtrl = c.controller === 'sh1106' ? 1 : (c.controller === 'ssd1309' ? 2 : 0);
      sendCCommand(
        `ssd1306 ${c.enabled ? 1 : 0} ${c.bus | 0} ${c.sda | 0} ${c.scl | 0} ${addr} ` +
        `${c.mosi == null ? 13 : (c.mosi | 0)} ${c.sck == null ? 14 : (c.sck | 0)} ` +
        `${c.dc == null ? 5 : (c.dc | 0)} ${c.cs == null ? 15 : (c.cs | 0)} ` +
        `${c.w | 0} ${c.h | 0} ${c.color | 0} ${c.rot | 0} ${sCtrl}`
      );
      break;
    }
    case 'hc595': {
      const bus = c.bus === 'hspi' ? 'hspi' : 'spi';
      sendCCommand(
        `hc595 ${c.enabled ? 1 : 0} ${bus} ${c.data == null ? 13 : (c.data | 0)} ` +
        `${c.clk == null ? 14 : (c.clk | 0)} ${c.latch == null ? 15 : (c.latch | 0)} ` +
        `${c.oe == null ? -1 : (c.oe | 0)} ${c.count == null ? 1 : (c.count | 0)}`
      );
      break;
    }
    case 'pcf8574': {
      const addr = '0x' + ((c.addr == null ? 0x20 : (c.addr | 0)) & 0x7f).toString(16);
      sendCCommand(
        `pcf8574 ${c.enabled ? 1 : 0} ${c.sda == null ? 4 : (c.sda | 0)} ` +
        `${c.scl == null ? 5 : (c.scl | 0)} ${addr}`
      );
      break;
    }
    case 'pcf_in': {
      const lv = (c.level == null || c.level < 0 || c.level === 'z') ? 'z' : (c.level ? '1' : '0');
      sendCCommand(`pcf_in ${c.pin | 0} ${lv}`);
      break;
    }
    case 'extgpio_snap':
      sendCCommand('extgpio_snap');
      break;
    case 'buzzer':
      sendCCommand(
        `buzzer ${c.idx | 0} ${c.enabled ? 1 : 0} ${c.type | 0} ${c.pin | 0} ` +
        `${c.active_high ? 1 : 0} ${c.freq | 0}`
      );
      break;
    case 'la_en':
      sendCCommand(`la_en ${c.enabled ? 1 : 0}`);
      break;
    case 'la_div':
      sendCCommand(`la_div ${Math.max(1, Math.min(8192, c.div | 0))}`);
      break;
    case 'la_trig':
      sendCCommand(`la_trig ${c.mode | 0} ${c.pin | 0}`);
      break;
    case 'la_arm':
      sendCCommand('la_arm');
      break;
    case 'la_clr':
      sendCCommand('la_clr');
      break;
    case 'la_cap':
      sendCCommand(`la_cap ${c.edges | 0} ${c.dur_us | 0}`);
      break;
    case 'la_snap':
    case 'disp_snap':
    case 'buzz_snap':
      sendCCommand(op);
      break;
    default:
      break;
  }
  return { ok: true };
}

self.onmessage = async ev => {
  const msg = ev.data || {};
  const id = msg.id;
  try {
    if (msg.type === 'init') {
      await ensureModule();
      emit({ t: 'profile', ...GENERIC_PROFILE });
      self.postMessage({ type: 'res', id, ok: true, data: { profiles: ['generic'] } });
    } else if (msg.type === 'boot') {
      const data = await bootFirmware(msg.bytes, msg.name, msg.flashBytes || null);
      self.postMessage({ type: 'res', id, ok: true, data });
    } else if (msg.type === 'cmd') {
      const data = await handleCmd(msg.cmd);
      self.postMessage({ type: 'res', id, ok: true, data });
    } else if (msg.type === 'trace') {
      // Run an image headless at full speed and return its code map: executed instruction starts and loaded window pointers.
      const mod = await ensureModule();
      stopLoop();
      const bin = msg.bytes instanceof Uint8Array ? msg.bytes : new Uint8Array(msg.bytes);
      if (bin.length < 16 || bin[0] !== 0xe9) throw new Error('Not a valid ESP8266 image (expected magic byte 0xE9 at offset 0).');
      mod._wasm_trace_start();
      const p = mod._malloc(bin.length);
      mod.HEAPU8.set(bin, p);
      const rc = mod._wasm_boot_mem(p, bin.length, 0);
      mod._free(p);
      if (rc !== 0) throw new Error('Firmware boot failed (code ' + rc + ')');
      sendCCommand('speed 0');
      const limit = Math.max(1, msg.seconds || 4) * 1e6, t0 = Date.now();
      while (mod._wasm_trace_us() < limit && Date.now() - t0 < (msg.wallMs || 120000)) {
        const rc2 = mod._wasm_step(8);
        if (rc2 !== 0) break;
      }
      const x = mod.HEAPU8.slice(mod._wasm_trace_ptr(0), mod._wasm_trace_ptr(0) + 0x20000);
      const f = mod.HEAPU8.slice(mod._wasm_trace_ptr(1), mod._wasm_trace_ptr(1) + 0x20000);
      mod._wasm_trace_stop();
      self.postMessage({ type: 'res', id, ok: true, data: { exec: x.buffer, ptrs: f.buffer, us: limit } }, [x.buffer, f.buffer]);
    } else if (msg.type === 'get_flash') {
      if (!M || !lastImage) throw new Error('No firmware loaded');
      const ptr = M._wasm_flash_ptr();
      const size = M._wasm_flash_size();
      if (!ptr || !size) throw new Error('Flash buffer not initialized');
      const copy = M.HEAPU8.slice(ptr, ptr + size);
      const fname = lastImage.name.replace(/\.bin$/i, '') + '.flash';
      self.postMessage({ type: 'res', id, ok: true, data: { bytes: copy.buffer, filename: fname } }, [copy.buffer]);
    } else {
      self.postMessage({ type: 'res', id, ok: false, error: 'Unknown worker message: ' + msg.type });
    }
  } catch (err) {
    self.postMessage({ type: 'res', id, ok: false, error: err && err.message ? err.message : String(err) });
  }
};
