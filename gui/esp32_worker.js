// ES Module Web Worker hosting Espressif esp-emu (WASM) for ESP32 / S3 / C3 / C6 / P4
// Bridges esp-emu's CosimPump (I2C/SPI/GPIO protobuf) directly into esp8266-emulator-gui's
// existing OLED (1/2/3/4-bit mixing, contrast, offset, start-line, mux) and ST7735 TFT panels,
// while also allowing dynamic attachment of bundled esp-emu .wasm virtual modules.

import initEmu, { WasmEmulator } from './esp32/pkg/esp_emu.js';
import { CosimPump, unpackFrame } from './esp32/cosim.js';
import pb from './esp32/vendor/esp_cosim_pb.js';

const {
  EmulatorMessage,
  Register,
  BusReply,
  BusOp,
  ProtoVersion,
} = pb.esp_cosim.v1;

let wasmReady = false;
let emu = null;
let pump = null;
let chipType = 'esp32';
let running = false;
let curSpeed = 1.0;
let loopScheduled = false;
let lastImage = null;
let bootCount = 0;
let lastStatsAt = 0;
let lastDispAt = 0;
let lastPinsAt = 0;
let totalCycles = 0;
let prevCycles = 0;
let prevWall = 0;
let pinLevels = 0xffffffffffffffffn;

// Display bridge peer
let dispChan = null;
let dispRegistered = false;

// Attached esp-emu .wasm virtual modules: id -> { worker, chan, name, file, config, state, ready }
const attachedParts = new Map();

// ---- Helpers ----
function emit(ev) {
  self.postMessage({ type: 'ev', ev });
}

function bytesToBase64(u8) {
  let bin = '';
  const chunk = 0x8000;
  for (let i = 0; i < u8.length; i += chunk) {
    bin += String.fromCharCode.apply(null, u8.subarray(i, i + chunk));
  }
  return btoa(bin);
}

function rgb444To565(r, g, b) {
  return (((r << 1) | (r >> 3)) << 11) | (((g << 2) | (g >> 2)) << 5) | ((b << 1) | (b >> 3));
}

function rgb888To565(r, g, b) {
  return ((r & 0xf8) << 8) | ((g & 0xfc) << 3) | (b >> 3);
}

function big(v) {
  if (typeof v === 'bigint') return v;
  if (typeof v === 'number') return BigInt(Math.trunc(v));
  if (v == null) return 0n;
  return BigInt(v.toString());
}

function sendCosim(port, msgObj) {
  if (!port) return;
  const payload = EmulatorMessage.encode(EmulatorMessage.create(msgObj)).finish();
  const buf = payload.buffer.slice(payload.byteOffset, payload.byteOffset + payload.byteLength);
  port.postMessage(buf, [buf]);
}

// ============================================================================
// Full SSD1306 OLED Emulator (1-bit + 2/3/4-bit temporal mixing, contrast 81h,
// display offset D3h, start line 40h-7Fh, mux A8h, remap, COM scan, invert)
// ============================================================================
const ssd = {
  enabled: false,
  controller: 'ssd1306', // 'ssd1306' | 'sh1106' | 'ssd1309'
  sda: 21,
  scl: 22,
  addr: 0x3c,
  w: 128,
  h: 64,
  color: 0, // 0=white, 1=cyan, 2=yellow-blue, 3=amber
  gddram: new Uint8Array(128 * 8),
  accum: new Float32Array(128 * 64), // temporal persistence for 2/3/4-bit mixing
  addrMode: 2, // 0=horiz, 1=vert, 2=page
  colStart: 0,
  colEnd: 127,
  pageStart: 0,
  pageEnd: 7,
  col: 0,
  page: 0,
  contrast: 0x7f,
  startLine: 0,
  displayOffset: 0,
  muxRatio: 64,
  segRemap: false,
  comScanDec: false,
  displayOn: false,
  entireOn: false,
  inverted: false,
  cmdExpect: 0,
  cmdCode: 0,
  cmdArgs: [],
  dirty: false,
  framesSinceDecay: 0,

  reset() {
    this.gddram.fill(0);
    this.accum.fill(0);
    this.addrMode = 2;
    this.colStart = 0; this.colEnd = 127;
    this.pageStart = 0; this.pageEnd = 7;
    this.col = 0; this.page = 0;
    this.contrast = 0x7f;
    this.startLine = 0;
    this.displayOffset = 0;
    this.muxRatio = 64;
    this.segRemap = false;
    this.comScanDec = false;
    this.displayOn = false;
    this.entireOn = false;
    this.inverted = false;
    this.cmdExpect = 0;
    this.cmdArgs.length = 0;
    this.dirty = true;
  },

  feedCmd(b) {
    if (this.cmdExpect > 0) {
      this.cmdArgs.push(b);
      this.cmdExpect--;
      if (this.cmdExpect === 0) {
        const a = this.cmdArgs;
        switch (this.cmdCode) {
          case 0x20: this.addrMode = a[0] & 3; break;
          case 0x21: this.colStart = a[0] & 0x7f; this.colEnd = a[1] & 0x7f; this.col = this.colStart; break;
          case 0x22: this.pageStart = a[0] & 7; this.pageEnd = a[1] & 7; this.page = this.pageStart; break;
          case 0x81: this.contrast = a[0] & 0xff; this.dirty = true; break;
          case 0xa8: this.muxRatio = Math.max(1, Math.min(64, (a[0] & 0x3f) + 1)); this.dirty = true; break;
          case 0xd3: this.displayOffset = a[0] & 0x3f; this.dirty = true; break;
          default: break;
        }
        this.cmdArgs.length = 0;
      }
      return;
    }
    if (b <= 0x0f) { this.col = (this.col & 0xf0) | (b & 0x0f); return; }
    if (b >= 0x10 && b <= 0x1f) { this.col = (this.col & 0x0f) | ((b & 0x0f) << 4); return; }
    if (b >= 0x40 && b <= 0x7f) { this.startLine = b & 0x3f; this.dirty = true; return; }
    if (b >= 0xb0 && b <= 0xb7) { this.page = b & 7; return; }
    switch (b) {
      case 0x20: case 0x81: case 0xa8: case 0xd3: case 0xd5: case 0xd9: case 0xda: case 0xdb: case 0x8d:
        this.cmdCode = b; this.cmdExpect = 1; this.cmdArgs.length = 0; break;
      case 0x21: case 0x22:
        this.cmdCode = b; this.cmdExpect = 2; this.cmdArgs.length = 0; break;
      case 0xa0: this.segRemap = false; this.dirty = true; break;
      case 0xa1: this.segRemap = true; this.dirty = true; break;
      case 0xa4: this.entireOn = false; this.dirty = true; break;
      case 0xa5: this.entireOn = true; this.dirty = true; break;
      case 0xa6: this.inverted = false; this.dirty = true; break;
      case 0xa7: this.inverted = true; this.dirty = true; break;
      case 0xae: this.displayOn = false; this.dirty = true; break;
      case 0xaf: this.displayOn = true; this.dirty = true; break;
      case 0xc0: this.comScanDec = false; this.dirty = true; break;
      case 0xc8: this.comScanDec = true; this.dirty = true; break;
      default: break;
    }
  },

  feedData(b) {
    const colOff = (this.controller === 'sh1106') ? 2 : 0;
    const dc = this.col - colOff;
    if (dc >= 0 && dc < 128) this.gddram[(this.page & 7) * 128 + dc] = b;
    if (this.addrMode === 0) {
      this.col++;
      if (this.col > this.colEnd) {
        this.col = this.colStart;
        this.page++;
        if (this.page > this.pageEnd) this.page = this.pageStart;
      }
    } else if (this.addrMode === 1) {
      this.page++;
      if (this.page > this.pageEnd) {
        this.page = this.pageStart;
        this.col++;
        if (this.col > this.colEnd) this.col = this.colStart;
      }
    } else {
      this.col = (this.controller === 'sh1106') ? ((this.col + 1) >= 132 ? 0 : (this.col + 1)) : ((this.col + 1) & 127);
    }
    this.dirty = true;
  },

  onI2cWrite(bytes) {
    if (!bytes || !bytes.length) return;
    let i = 0;
    while (i < bytes.length) {
      const ctrl = bytes[i++];
      const co = (ctrl & 0x80) !== 0;
      const dc = (ctrl & 0x40) !== 0;
      if (co) {
        if (i < bytes.length) {
          if (dc) this.feedData(bytes[i++]);
          else this.feedCmd(bytes[i++]);
        }
      } else {
        if (dc) {
          while (i < bytes.length) this.feedData(bytes[i++]);
        } else {
          while (i < bytes.length) this.feedCmd(bytes[i++]);
        }
      }
    }
    // Accumulate subframe into temporal persistence buffer (supports 2/3/4-bit mixing + contrast)
    if (this.dirty) this.sampleFrame();
  },

  sampleFrame() {
    const w = this.w, h = this.h;
    const cScale = 0.25 + 0.75 * (this.contrast / 255);
    const alpha = 0.42; // blends multi-pass 2/3/4-bit greyscale subframes smoothly
    for (let y = 0; y < h; y++) {
      const rowActive = y < this.muxRatio;
      const comRow = this.comScanDec ? (h - 1 - y) : y;
      const srcY = (comRow + this.displayOffset + this.startLine) & 63;
      const page = srcY >> 3;
      const bit = 1 << (srcY & 7);
      const rowOff = y * w;
      for (let x = 0; x < w; x++) {
        let on = false;
        if (this.displayOn && rowActive) {
          if (this.entireOn) {
            on = true;
          } else {
            const srcX = this.segRemap ? (w - 1 - x) : x;
            on = (this.gddram[page * 128 + (srcX & 127)] & bit) !== 0;
          }
          if (this.inverted) on = !on;
        }
        const target = on ? cScale : 0.0;
        const p = rowOff + x;
        this.accum[p] = this.accum[p] * (1 - alpha) + target * alpha;
      }
    }
  },

  renderRgb565Base64() {
    const w = this.w, h = this.h;
    const out = new Uint8Array(w * h * 2);
    for (let y = 0; y < h; y++) {
      const rowOff = y * w;
      for (let x = 0; x < w; x++) {
        const lum = Math.max(0, Math.min(1, this.accum[rowOff + x]));
        let r, g, b;
        if (this.color === 0) { // Yel/Blu dual-zone (matches gui/index.html #ssdCol=0)
          if (y < 16) { r = (lum * 255) | 0; g = (lum * 220) | 0; b = (lum * 40) | 0; }
          else { r = (lum * 60) | 0; g = (lum * 200) | 0; b = (lum * 255) | 0; }
        } else if (this.color === 2) { // Blue/Cyan
          r = (lum * 70) | 0; g = (lum * 210) | 0; b = (lum * 255) | 0;
        } else if (this.color === 3) { // Yellow/Amber
          r = (lum * 255) | 0; g = (lum * 210) | 0; b = (lum * 40) | 0;
        } else { // White (#ssdCol=1)
          r = g = b = (lum * 255) | 0;
        }
        const c565 = rgb888To565(r, g, b);
        const o = (rowOff + x) * 2;
        out[o] = c565 & 0xff;
        out[o + 1] = (c565 >> 8) & 0xff;
      }
    }
    this.dirty = false;
    return bytesToBase64(out);
  },
};

// ============================================================================
// MIPI DBI SPI TFT, full frame memory: ST7735 / ST7789 / ILI9341 / ILI9488 / GC9A01 / ST7796
// Same model as src/components/tft_spi.c: MADCTL MV/MX/MY across the whole GRAM, a glass window
// (fixed = hardware position, follow = earlier panel-sized picture), RAMWRC, 12-bit COLMOD, vertical
// scroll, partial / idle / sleep, glass flip, rotation and an optional backlight pin.
// (SPI + cycle-accurate DC pin from SpiTransfer.pinLevels)
// ============================================================================
const TFT_GRAM = { st7735: [132, 162], st7789: [240, 320], ili9341: [240, 320], ili9488: [320, 480], gc9a01: [240, 240], st7796: [320, 480] };
const st = {
  enabled: false,
  controller: 'st7735',
  cs: 5,
  dc: 2,
  sck: 18,
  mosi: 23,
  w: 128,
  h: 160,
  rot: 0,
  xOff: 0,
  yOff: 0,
  winFixed: false,  // true: xOff/yOff place the glass in frame memory (hardware); false: follow MADCTL
  gramW: 0, gramH: 0, // frame-memory override (0 = controller native)
  gramRandom: false, // power-on frame memory: per-unit noise (same at every power-up) or black
  gramSeed: 0x7F7135,
  flip: 0,          // 1 = x, 2 = y, 3 = both (glass glued mirrored)
  bl: -1,           // backlight GPIO, -1 = always lit
  blLow: false,
  blOnAt: -1e9,
  panelBgr: false, // native panel BGR order (true on ST7735 Green/Mini & ILI9341)
  panelInv: false, // native IPS inversion (true on ST7789 IPS where INVON 0x21 = normal)
  gw: 132, gh: 162,
  gram: new Uint16Array(480 * 480),
  dispOn: true,
  sleep: false,
  idle: false,
  partial: false, psl: 0, pel: 161,
  scroll: false, tfa: 0, vsa: 162, bfa: 0, vsp: 0,
  curCmd: 0,
  args: [],
  x0: 0, x1: 127,
  y0: 0, y1: 159,
  px: 0, py: 0,
  ramwr: false,
  pixBuf: [0, 0, 0],
  pixIdx: 0,
  colmod: 0x05, // low 3 bits: 3 = 12-bit, 5 = RGB565, 6 = RGB666, 7 = 24-bit (ST7789)
  madctl: 0,
  inverted: false,
  dirty: false,

  updateGram() {
    const n = TFT_GRAM[this.controller] || TFT_GRAM.st7735;
    let gw = this.gramW > 0 ? this.gramW : n[0], gh = this.gramH > 0 ? this.gramH : n[1];
    gw = Math.min(480, Math.max(gw, this.xOff + this.w));
    gh = Math.min(480, Math.max(gh, this.yOff + this.h));
    if (gw !== this.gw || gh !== this.gh) { this.gw = gw; this.gh = gh; this.fillPowerOn(); }
    if (!this.scroll) { this.tfa = 0; this.vsa = this.gh; this.bfa = 0; }
    if (this.pel >= this.gh) this.pel = this.gh - 1;
    this.dirty = true;
  },

  resetRegs() {
    this.curCmd = 0;
    this.args.length = 0;
    this.x0 = 0; this.x1 = this.w - 1;
    this.y0 = 0; this.y1 = this.h - 1;
    this.px = 0; this.py = 0;
    this.ramwr = false;
    this.pixIdx = 0;
    this.inverted = false;
    this.dispOn = true;
    this.sleep = false; this.idle = false; this.partial = false;
    this.psl = 0; this.pel = this.gh - 1;
    this.scroll = false; this.tfa = 0; this.vsa = this.gh; this.bfa = 0; this.vsp = 0;
    this.dirty = true;
  },

  // Same noise as tft_spi_power_on_pixel(): depends only on the seed and the cell
  powerOnPixel(col, row) {
    let h = (this.gramSeed ^ Math.imul(row, 0x9E3779B1) ^ Math.imul(col, 0x85EBCA77)) >>> 0;
    h ^= h >>> 16; h = Math.imul(h, 0x7FEB352D);
    h ^= h >>> 15; h = Math.imul(h, 0x846CA68B);
    h ^= h >>> 16;
    return h & 0xffff;
  },
  fillPowerOn() {
    if (!this.gramRandom) { this.gram.fill(0); return; }
    for (let r = 0; r < this.gh; r++)
      for (let c = 0; c < this.gw; c++) this.gram[r * this.gw + c] = this.powerOnPixel(c, r);
  },

  reset() {
    this.fillPowerOn();
    this.madctl = 0;
    this.colmod = (this.controller === 'ili9488') ? 0x06 : 0x05;
    this.resetRegs();
  },

  has12bit() { return this.controller === 'st7735' || this.controller === 'st7789' || this.controller === 'gc9a01' || this.controller === 'st7796'; },
  groupBytes() {
    const f = this.colmod & 7;
    if (f === 3 && this.has12bit()) return 3;
    if (f === 6) return 3;
    if (f === 7 && this.controller === 'st7789') return 3;
    return 2;
  },

  mapAddr(x, y) {
    let a = x, b = y;
    if (this.madctl & 0x20) { a = y; b = x; }
    if (this.madctl & 0x40) a = this.gw - 1 - a;
    if (this.madctl & 0x80) b = this.gh - 1 - b;
    return [a, b];
  },

  writePixel(c565) {
    if (this.madctl & 0x08) c565 = ((c565 & 0x001f) << 11) | (c565 & 0x07e0) | ((c565 >> 11) & 0x001f);
    const [pc, pr] = this.mapAddr(this.px, this.py);
    if (pc >= 0 && pc < this.gw && pr >= 0 && pr < this.gh) this.gram[pr * this.gw + pc] = c565;
    this.px++;
    if (this.px > this.x1) {
      this.px = this.x0;
      this.py++;
      if (this.py > this.y1) this.py = this.y0;
    }
  },

  execCmd(cmd) {
    this.curCmd = cmd;
    this.args.length = 0;
    this.pixIdx = 0;
    this.ramwr = false;
    switch (cmd) {
      case 0x01: this.madctl = 0; this.resetRegs(); break;          // SWRESET: memory kept
      case 0x10: this.sleep = true; break;
      case 0x11: this.sleep = false; break;
      case 0x12: this.partial = true; this.scroll = false; break;
      case 0x13: this.partial = false; this.scroll = false; break;
      case 0x20: this.inverted = false; break;
      case 0x21: this.inverted = true; break;
      case 0x28: this.dispOn = false; break;
      case 0x29: this.dispOn = true; break;
      case 0x2c: this.ramwr = true; this.px = this.x0; this.py = this.y0; break;
      case 0x3c: this.ramwr = this.controller !== 'st7735'; break;   // RAMWRC (no 3Ch on ST7735)
      case 0x38: this.idle = false; break;
      case 0x39: this.idle = true; break;
      default: break;
    }
    this.dirty = true;
  },

  onSpiTransfer(tx, dcHigh) {
    if (!tx || !tx.length) return;
    if (!dcHigh) {
      for (let i = 0; i < tx.length; i++) this.execCmd(tx[i]);
      return;
    }
    if (this.ramwr) {
      const n = this.groupBytes();
      const b12 = n === 3 && (this.colmod & 7) === 3;
      const pb = this.pixBuf;
      for (let i = 0; i < tx.length; i++) {
        pb[this.pixIdx++] = tx[i];
        if (b12) {
          if (this.pixIdx === 2) this.writePixel(rgb444To565(pb[0] >> 4, pb[0] & 15, pb[1] >> 4));
          else if (this.pixIdx === 3) { this.writePixel(rgb444To565(pb[1] & 15, pb[2] >> 4, pb[2] & 15)); this.pixIdx = 0; }
        } else if (this.pixIdx >= n) {
          const c565 = (n === 3) ? rgb888To565(pb[0], pb[1], pb[2]) : ((pb[0] << 8) | pb[1]);
          this.pixIdx = 0;
          this.writePixel(c565);
        }
      }
      this.dirty = true;
      return;
    }
    for (let i = 0; i < tx.length; i++) {
      if (this.args.length < 8) this.args.push(tx[i]);
      const a = this.args, n = a.length;
      const a01 = (a[0] << 8) | a[1], a23 = (a[2] << 8) | a[3], a45 = (a[4] << 8) | a[5];
      if (this.curCmd === 0x2a && n === 4) { this.x0 = a01; this.x1 = a23; this.px = this.x0; }
      else if (this.curCmd === 0x2b && n === 4) { this.y0 = a01; this.y1 = a23; this.py = this.y0; }
      else if (this.curCmd === 0x30 && n === 4) { this.psl = a01; this.pel = a23; this.dirty = true; }
      else if (this.curCmd === 0x33 && n === 6) { this.tfa = a01; this.vsa = a23; this.bfa = a45; this.dirty = true; }
      else if (this.curCmd === 0x37 && n === 2) { this.vsp = a01; this.scroll = true; this.dirty = true; }
      else if (this.curCmd === 0x36 && n === 1) { this.madctl = a[0]; this.dirty = true; }
      else if (this.curCmd === 0x3a && n === 1) { this.colmod = a[0] & 0x07; }
    }
  },

  // Backlight: lit while the pin is active, or was within the last 20 ms (PWM reads as lit)
  onPinLevels(levels) {
    if (this.bl < 0) return;
    const hi = ((levels >> BigInt(this.bl)) & 1n) !== 0n;
    if (hi !== this.blLow) this.blOnAt = performance.now();
    this.blLevelHigh = hi;
    this.dirty = true;
  },
  backlightLit() {
    if (this.bl < 0) return true;
    if (this.blLevelHigh !== undefined && this.blLevelHigh !== this.blLow) return true;
    return performance.now() - this.blOnAt < 20;
  },

  scrollLine(n) {
    if (!this.scroll) return n;
    if (this.vsa <= 0 || this.tfa + this.vsa + this.bfa !== this.gh) return n;
    if (n < this.tfa || n >= this.tfa + this.vsa) return n;
    let rel = ((this.vsp - this.tfa) + (n - this.tfa)) % this.vsa;
    if (rel < 0) rel += this.vsa;
    return this.tfa + rel;
  },
  inPartial(n) {
    if (!this.partial) return true;
    return this.psl <= this.pel ? (n >= this.psl && n <= this.pel) : (n >= this.psl || n <= this.pel);
  },

  viewSize() {
    const mv = !this.winFixed && (this.madctl & 0x20) !== 0;
    return mv ? { w: this.h, h: this.w } : { w: this.w, h: this.h };
  },
  logicalSize() {
    const v = this.viewSize();
    return (this.rot & 1) ? { w: v.h, h: v.w } : v;
  },

  renderRgb565Base64() {
    const { w: vw, h: vh } = this.viewSize();
    const ow = (this.rot & 1) ? vh : vw;
    const out = new Uint8Array(vw * vh * 2);
    this.lastLit = this.backlightLit();
    if (this.dispOn && !this.sleep && this.lastLit) {
      const mv = (this.madctl & 0x20) !== 0;
      const lw = mv ? this.h : this.w, lh = mv ? this.w : this.h;
      const ox = mv ? this.yOff : this.xOff, oy = mv ? this.xOff : this.yOff;
      for (let vy = 0; vy < vh; vy++) {
        for (let vx = 0; vx < vw; vx++) {
          let pc, line;
          if (this.winFixed) { pc = this.xOff + vx; line = this.yOff + vy; }
          else {
            const x = ((this.madctl & 0x40) ? (lw - 1 - vx) : vx) + ox;
            const y = ((this.madctl & 0x80) ? (lh - 1 - vy) : vy) + oy;
            [pc, line] = this.mapAddr(x, y);
          }
          let c = 0;
          if (pc >= 0 && pc < this.gw && line >= 0 && line < this.gh && this.inPartial(line)) {
            c = this.gram[this.scrollLine(line) * this.gw + pc];
            if (this.panelBgr) c = ((c & 0x001f) << 11) | (c & 0x07e0) | ((c >> 11) & 0x001f);
            if (this.idle) c = ((c & 0x8000) ? 0xf800 : 0) | ((c & 0x0400) ? 0x07e0 : 0) | ((c & 0x0010) ? 0x001f : 0);
            if (this.inverted !== !!this.panelInv) c ^= 0xffff;
          }
          const sx = (this.flip & 1) ? (vw - 1 - vx) : vx;
          const sy = (this.flip & 2) ? (vh - 1 - vy) : vy;
          let dx = sx, dy = sy;
          if (this.rot === 1) { dx = vh - 1 - sy; dy = sx; }
          else if (this.rot === 2) { dx = vw - 1 - sx; dy = vh - 1 - sy; }
          else if (this.rot === 3) { dx = sy; dy = vw - 1 - sx; }
          const o = (dy * ow + dx) * 2;
          out[o] = c & 0xff;
          out[o + 1] = (c >> 8) & 0xff;
        }
      }
    }
    this.dirty = false;
    return bytesToBase64(out);
  },
};

// ============================================================================
// Co-simulation display bridge peer (speaks esp_cosim.v1 directly in JS)
// ============================================================================
function buildDisplayClaims() {
  const claims = [];
  if (ssd.enabled) {
    claims.push({ i2c: { addr: ssd.addr, sclPin: ssd.scl, sdaPin: ssd.sda } });
  }
  if (st.enabled) {
    claims.push({ spi: { csPin: st.cs, clkPin: st.sck, mosiPin: st.mosi } });
    claims.push({ gpio: { watchPins: st.bl >= 0 && st.bl !== st.dc ? [st.dc, st.bl] : [st.dc] } });
  }
  return claims;
}

function handleDisplayCosimFrame(ev) {
  const { payload } = unpackFrame(new Uint8Array(ev.data));
  let msg;
  try {
    msg = EmulatorMessage.decode(payload);
  } catch (_) {
    return;
  }
  if (msg.registerAck) {
    dispRegistered = !!msg.registerAck.accepted;
    pinLevels = big(msg.registerAck.pinLevels);
    st.onPinLevels(pinLevels);
    return;
  }
  if (msg.gpioLevel) {
    const bit = 1n << BigInt(msg.gpioLevel.pin);
    pinLevels = msg.gpioLevel.level ? (pinLevels | bit) : (pinLevels & ~bit);
    st.onPinLevels(pinLevels);
    return;
  }
  if (msg.busRequest) {
    const req = msg.busRequest;
    if (req.i2c) {
      if (ssd.enabled && req.i2c.write && req.i2c.write.length) {
        ssd.onI2cWrite(req.i2c.write);
      }
      const rxLen = req.i2c.readLen || 0;
      sendCosim(dispChan.port2, {
        busReply: BusReply.create({
          correlationId: req.correlationId,
          ack: true,
          data: new Uint8Array(rxLen),
          op: BusOp.BUS_OP_I2C,
        }),
      });
    } else if (req.spi) {
      const levels = req.spi.pinLevels != null ? big(req.spi.pinLevels) : pinLevels;
      const dcHigh = ((levels >> BigInt(st.dc)) & 1n) !== 0n;
      if (st.enabled && req.spi.tx && req.spi.tx.length) {
        st.onSpiTransfer(req.spi.tx, dcHigh);
      }
      if (req.spi.rxLen > 0) {
        sendCosim(dispChan.port2, {
          busReply: BusReply.create({
            correlationId: req.correlationId,
            ack: true,
            data: new Uint8Array(req.spi.rxLen),
            op: BusOp.BUS_OP_SPI,
          }),
        });
      }
    }
  }
}

function rebuildCosim() {
  if (!emu) return;
  if (pump) {
    try { pump.stop(); } catch (_) {}
    pump = null;
  }
  if (dispChan) {
    try { dispChan.port1.close(); dispChan.port2.close(); } catch (_) {}
    dispChan = null;
  }
  dispRegistered = false;

  const ports = {};
  const dispClaims = buildDisplayClaims();
  if (dispClaims.length > 0) {
    dispChan = new MessageChannel();
    dispChan.port2.onmessage = handleDisplayCosimFrame;
    ports.minespclone_displays = dispChan.port1;
  }

  for (const [id, info] of attachedParts) {
    if (info.worker) {
      try { info.worker.terminate(); } catch (_) {}
    }
    const ch = new MessageChannel();
    const w = new Worker('./esp32/part-worker.js', { type: 'module' });
    info.worker = w;
    info.chan = ch;
    info.ready = false;
    w.onmessage = (e) => {
      const m = e.data || {};
      if (m.type === 'ready') {
        info.ready = true;
        emitPartList();
      } else if (m.type === 'state') {
        info.state = m.values || null;
        emitPartList();
      } else if (m.type === 'error') {
        info.error = m.text;
        emitPartList();
      }
    };
    ports[id] = { port: ch.port1, worker: w };
  }

  if (Object.keys(ports).length > 0) {
    pump = new CosimPump(emu, ports);
    if (dispChan) {
      sendCosim(dispChan.port2, {
        register: Register.create({
          protoVersion: ProtoVersion.PROTO_VERSION_CURRENT,
          name: 'minespclone_displays',
          claims: dispClaims,
        }),
      });
    }
    for (const [id, info] of attachedParts) {
      info.worker.postMessage(
        { type: 'start', port: info.chan.port2, module: info.bytes.slice(0), config: info.config },
        [info.chan.port2]
      );
    }
  }
}

function emitPartList() {
  const list = [];
  for (const [id, info] of attachedParts) {
    list.push({
      id,
      kind: info.kind,
      config: info.config,
      ready: !!info.ready,
      error: info.error || null,
      state: info.state || null,
    });
  }
  emit({ t: 'esp32_parts', parts: list });
}

// ============================================================================
// Main Emulation Loop (MessageChannel zero-delay scheduling)
// ============================================================================
const yieldChan = new MessageChannel();
yieldChan.port1.onmessage = () => {
  loopScheduled = false;
  if (running) stepLoop();
};

function scheduleNext(delayMs) {
  if (!running || loopScheduled) return;
  loopScheduled = true;
  if (delayMs > 1) {
    setTimeout(() => {
      loopScheduled = false;
      if (running) stepLoop();
    }, delayMs);
  } else {
    yieldChan.port2.postMessage(0);
  }
}

function flushDisplay(force) {
  const now = performance.now();
  if (!force && now - lastDispAt < 33) return;
  const payload = { t: 'disp' };
  let send = false;
  if (st.enabled && (st.dirty || force || (st.bl >= 0 && st.backlightLit() !== st.lastLit))) {
    const sz = st.logicalSize();
    payload.st = { en: true, w: sz.w, h: sz.h, rgb: st.renderRgb565Base64() };
    send = true;
  }
  if (ssd.enabled && (ssd.dirty || force)) {
    payload.ssd = { en: true, w: ssd.w, h: ssd.h, rgb: ssd.renderRgb565Base64() };
    send = true;
  }
  if (send) {
    emit(payload);
    lastDispAt = now;
  }
}

function flushStats() {
  const now = performance.now();
  if (now - lastStatsAt < 250) return;
  const dt = Math.max(0.001, (now - prevWall) / 1000);
  const cyc = Number(emu.cycles ? emu.cycles() : 0);
  const dcyc = Math.max(0, cyc - prevCycles);
  const us = Number(emu.emulated_us ? emu.emulated_us() : 0);
  const mips = (dcyc / dt) / 1e6;
  const ratio = us > 0 && lastStatsAt > 0 ? Math.min(99, (dcyc / (160e6 * dt))) : 0;
  prevCycles = cyc;
  prevWall = now;
  lastStatsAt = now;
  emit({ t: 'stats', vt: us / 1e6, mips: +mips.toFixed(2), ratio: +ratio.toFixed(2), boot: bootCount });

  // Poll attached virtual module states periodically
  for (const [, info] of attachedParts) {
    if (info.worker && info.ready) {
      info.worker.postMessage({ type: 'state' });
    }
  }
}

function flushPins() {
  const now = performance.now();
  if (now - lastPinsAt < 50 || !emu || !emu.gpio_state) return;
  lastPinsAt = now;
  try {
    const raw = emu.gpio_state();
    // Convert lower 17 GPIOs into esp8266-emulator-gui's pin event format
    const mask = Number(big(raw) & 0x1ffffn);
    emit({ t: 'pins', out: mask, oe: 0x1ffff, in: mask });
  } catch (_) {}
}

function stepLoop() {
  if (!running || !emu) return;
  const t0 = performance.now();
  const budgetMs = curSpeed === 0 ? 12 : 6;
  let delayMs = 0;

  try {
    while (performance.now() - t0 < budgetMs) {
      if (pump) pump.drain();
      if (emu.cosim_awaiting_device && emu.cosim_awaiting_device()) {
        delayMs = 2;
        break;
      }
      const out = emu.run_batch(curSpeed === 0 ? 25000 : 5000);
      if (pump) pump.drain();
      if (out && out.length) {
        emit({ t: 'uart', u: 0, w: 1, text: out });
      }
      if (emu.faulted && emu.faulted()) {
        const rep = emu.fault_report ? emu.fault_report() : 'CPU fault';
        emit({ t: 'uart', u: 0, w: 1, text: '\r\n[esp-emu FAULT] ' + rep + '\r\n' });
        emit({ t: 'stage', stage: 'halted' });
        running = false;
        flushDisplay(true);
        return;
      }
      if (curSpeed > 0 && emu.throttle_delay_ms) {
        const d = emu.throttle_delay_ms(performance.now());
        if (d > 1) {
          delayMs = Math.min(20, d / curSpeed);
          break;
        }
      }
    }
  } catch (err) {
    running = false;
    emit({ t: 'halt', m: 'esp-emu runtime error: ' + err.message });
    return;
  }

  flushDisplay(false);
  flushPins();
  flushStats();
  scheduleNext(delayMs);
}

// ============================================================================
// Lifecycle & Command Handler (parity with gui/wasm_worker.js)
// ============================================================================
async function ensureWasm() {
  if (wasmReady) return;
  await initEmu();
  wasmReady = true;
}

function bootFirmware(bytes, name) {
  running = false;
  if (pump) { try { pump.stop(); } catch (_) {} pump = null; }
  if (emu) { try { emu.free(); } catch (_) {} emu = null; }

  emu = new WasmEmulator(chipType);
  if (emu.has_default_rom && emu.has_default_rom()) {
    emu.load_default_rom();
  }
  if (emu.set_console) emu.set_console('uart0');
  emu.load_firmware(new Uint8Array(bytes));
  lastImage = { bytes: new Uint8Array(bytes), name: name || 'firmware.bin' };
  bootCount++;
  prevCycles = 0;
  prevWall = performance.now();
  lastStatsAt = prevWall;
  ssd.reset();
  st.reset();
  rebuildCosim();
  running = true;
  emit({ t: 'stage', stage: 'running' });
  emit({ t: 'uart', u: 0, w: 1, text: `[esp-emu] Booted ${name || 'firmware.bin'} on ${chipType.toUpperCase()} (${bytes.length} B)\r\n` });
  scheduleNext(0);
}

self.onmessage = async (ev) => {
  const msg = ev.data || {};
  const id = msg.id;
  const reply = (ok, data, error) => {
    if (id != null) self.postMessage({ type: 'res', id, ok, data, error });
  };

  try {
    if (msg.type === 'init') {
      if (msg.chip) chipType = msg.chip;
      await ensureWasm();
      emit({ t: 'stage', stage: 'no image' });
      reply(true, { ok: true, chip: chipType });
      return;
    }

    if (msg.type === 'set_chip') {
      chipType = msg.chip || 'esp32';
      if (lastImage) bootFirmware(lastImage.bytes, lastImage.name);
      reply(true, { chip: chipType });
      return;
    }

    if (msg.type === 'boot') {
      await ensureWasm();
      bootFirmware(msg.bytes, msg.name);
      reply(true, { ok: true, name: msg.name, size: msg.bytes.length, chip: chipType });
      return;
    }

    if (msg.type === 'attach_part') {
      const { partId, kind, file, config } = msg;
      const res = await fetch(`./esp32/${file}`);
      if (!res.ok) throw new Error(`Failed to fetch ./esp32/${file} (HTTP ${res.status})`);
      const bytes = new Uint8Array(await res.arrayBuffer());
      attachedParts.set(partId, { kind, file, bytes, config: config || {}, worker: null, chan: null, ready: false, state: null });
      if (emu) rebuildCosim();
      emitPartList();
      reply(true, { ok: true, partId });
      return;
    }

    if (msg.type === 'detach_part') {
      const info = attachedParts.get(msg.partId);
      if (info && info.worker) { try { info.worker.terminate(); } catch (_) {} }
      attachedParts.delete(msg.partId);
      if (emu) rebuildCosim();
      emitPartList();
      reply(true, { ok: true });
      return;
    }

    if (msg.type === 'part_input') {
      const info = attachedParts.get(msg.partId);
      if (info && info.worker && info.ready) {
        info.worker.postMessage({ type: 'input', key: msg.key, value: msg.value });
        info.worker.postMessage({ type: 'state' });
      }
      reply(true, { ok: true });
      return;
    }

    if (msg.type === 'cmd') {
      const c = msg.cmd || {};
      if (c.cmd === 'speed') {
        curSpeed = Number(c.speed) || 0;
      } else if (c.cmd === 'reset' || c.cmd === 'reboot') {
        if (lastImage) bootFirmware(lastImage.bytes, lastImage.name);
      } else if (c.cmd === 'pause') {
        running = false;
        emit({ t: 'stage', stage: 'paused' });
      } else if (c.cmd === 'resume') {
        if (emu && !running) { running = true; emit({ t: 'stage', stage: 'running' }); scheduleNext(0); }
      } else if (c.cmd === 'uart' && emu && emu.uart_input) {
        const text = c.text != null ? String(c.text) : '';
        if (text) {
          const enc = new TextEncoder();
          emu.uart_input(enc.encode(text));
        }
      } else if (c.cmd === 'pin' && emu && emu.gpio_set_input) {
        emu.gpio_set_input(c.pin | 0, !!c.high);
      } else if (c.cmd === 'ssd1306') {
        const changed = (ssd.enabled !== !!c.enabled) || (ssd.sda !== (c.sda | 0)) || (ssd.scl !== (c.scl | 0));
        ssd.enabled = !!c.enabled;
        if (c.controller) ssd.controller = String(c.controller);
        if (c.sda != null) ssd.sda = c.sda | 0;
        if (c.scl != null) ssd.scl = c.scl | 0;
        if (c.addr != null) ssd.addr = c.addr | 0;
        if (c.w) ssd.w = c.w | 0;
        if (c.h) ssd.h = c.h | 0;
        if (c.color != null) ssd.color = c.color | 0;
        if (changed && emu) rebuildCosim();
        flushDisplay(true);
      } else if (c.cmd === 'st7735') {
        const changed = (st.enabled !== !!c.enabled) || (st.cs !== (c.cs | 0)) || (st.dc !== (c.dc | 0)) ||
          (c.bl != null && st.bl !== (c.bl | 0));
        st.enabled = !!c.enabled;
        if (c.controller) {
          st.controller = String(c.controller);
          // ILI9488 4-wire SPI defaults to 18-bit RGB666 (overridable via COLMOD 0x3A)
          st.colmod = (st.controller === 'ili9488') ? 0x06 : 0x05;
        }
        if (c.cs != null) st.cs = c.cs | 0;
        if (c.dc != null) st.dc = c.dc | 0;
        if (c.sck != null) st.sck = c.sck | 0;
        if (c.mosi != null) st.mosi = c.mosi | 0;
        if (c.w) st.w = c.w | 0;
        if (c.h) st.h = c.h | 0;
        if (c.rot != null) st.rot = c.rot | 0;
        if (c.xOff != null) st.xOff = c.xOff | 0;
        if (c.yOff != null) st.yOff = c.yOff | 0;
        if (c.bgr != null) st.panelBgr = !!c.bgr;
        if (c.inv != null) st.panelInv = !!c.inv;
        if (c.winFixed != null) st.winFixed = !!c.winFixed;
        if (!st.winFixed) { st.xOff = Math.min(128, Math.max(0, st.xOff)); st.yOff = Math.min(128, Math.max(0, st.yOff)); }
        if (c.gramW != null) st.gramW = c.gramW | 0;
        if (c.gramH != null) st.gramH = c.gramH | 0;
        if (c.flip != null) st.flip = c.flip & 3;
        if (c.bl != null) { st.bl = (c.bl | 0) >= 0 && (c.bl | 0) <= 48 ? (c.bl | 0) : -1; st.blLevelHigh = undefined; }
        if (c.blLow != null) st.blLow = !!c.blLow;
        const gramRandom = (c.gramInit || 'auto') === 'auto' ? st.winFixed : c.gramInit === 'random';
        const gramSeed = c.gramSeed == null ? st.gramSeed : (c.gramSeed >>> 0);
        const refill = gramRandom !== st.gramRandom || (gramRandom && gramSeed !== st.gramSeed);
        st.gramRandom = gramRandom; st.gramSeed = gramSeed;
        const ogw = st.gw, ogh = st.gh;
        st.updateGram();
        if (refill && ogw === st.gw && ogh === st.gh) st.fillPowerOn();
        st.x1 = st.w - 1; st.y1 = st.h - 1;
        if (changed && emu) rebuildCosim();
        flushDisplay(true);
      }
      reply(true, { ok: true });
      return;
    }

    reply(false, null, 'Unknown esp32_worker message: ' + msg.type);
  } catch (err) {
    reply(false, null, err && err.message ? err.message : String(err));
  }
};
