// Runs an ESP8266 image in the WASM emulator (wasm_worker.js) and returns what it learned about the image:
// the flash offsets of every executed instruction start and the pointers the firmware loaded from flash.
// FlashRelocate.shift() uses both to move code and data around bad sectors without needing an ELF.
(function (root, factory) {
  if (typeof module === 'object' && module.exports) module.exports = factory();
  else root.ShiftTrace = factory();
})(typeof self !== 'undefined' ? self : this, function () {
  'use strict';
  function bitmapToList(buf, lo, hi, filter) {
    const b = new Uint8Array(buf), out = [];
    for (let o = lo; o < hi; o++) if (b[o >> 3] & (1 << (o & 7))) out.push(o);
    return filter ? out.filter(filter) : out;
  }
  // image: flat flash image starting at 0x0; seconds of emulated time to run. workerUrl: where wasm_worker.js lives.
  function run(image, seconds, workerUrl) {
    return new Promise((resolve, reject) => {
      let w;
      try { w = new Worker(workerUrl || './wasm_worker.js'); } catch (e) { reject(e); return; }
      const done = (fn, v) => { w.terminate(); fn(v); };
      w.onerror = e => done(reject, new Error('emulator worker failed: ' + (e.message || 'could not load wasm_worker.js / esp8266emu.js')));
      w.onmessage = ev => {
        const m = ev.data || {};
        if (m.type !== 'res' || m.id !== 1) return;
        if (!m.ok) { done(reject, new Error(m.error || 'trace failed')); return; }
        const exec = bitmapToList(m.data.exec, 0x10000, 0x100000);
        const ptrs = bitmapToList(m.data.ptrs, 0x10000, 0x100000, o => !(o & 1));
        done(resolve, { exec, ptrs });
      };
      w.postMessage({ type: 'trace', id: 1, bytes: image, seconds: seconds || 4 });
    });
  }
  // The window addresses the program loaded are the 32-bit values themselves; the worker records them as offsets.
  return { run };
});
