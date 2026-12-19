// Checks the ESP32 web worker's TFT model (gui/esp32_worker.js `st`) against the same cases as
// tests/tft_spi.c: rotations on a 240x240 ST7789, 12-bit COLMOD, RAMWRC, scroll, follow window,
// glass flip, backlight and power-on noise. Run: node tests/tft_web.mjs
import { readFileSync } from 'node:fs';

const src = readFileSync(new URL('../gui/esp32_worker.js', import.meta.url), 'utf8');
const a = src.indexOf('const TFT_GRAM');
const b = src.indexOf('// Co-simulation display bridge peer');
if (a < 0 || b < 0) throw new Error('TFT model not found in gui/esp32_worker.js');
const model = src.slice(a, src.lastIndexOf('// ====', b));
const helpers = [
  'function bytesToBase64(u8) { return Buffer.from(u8).toString("base64"); }',
  'function rgb888To565(r, g, b) { return ((r & 0xf8) << 8) | ((g & 0xfc) << 3) | ((b & 0xf8) >> 3); }',
  src.slice(src.indexOf('function rgb444To565'), src.indexOf('function rgb888To565')),
].join('\n');
const st = new Function('Buffer', 'performance', helpers + model + '\nreturn st;')(Buffer, performance);

let fails = 0;
const CHECK = (c, m) => { if (!c) { fails++; console.log('FAIL', m); } };
function cfg(o){ Object.assign(st,{enabled:true,controller:'st7789',w:240,h:240,xOff:0,yOff:0,winFixed:true,flip:0,rot:0,bl:-1,panelBgr:false,panelInv:false},o); st.updateGram(); st.reset(); }
function send(dc,...b){ st.onSpiTransfer(Uint8Array.from(b), dc); }
function win(x0,y0,x1,y1){ send(false,0x2a); send(true,x0>>8,x0&255,x1>>8,x1&255); send(false,0x2b); send(true,y0>>8,y0&255,y1>>8,y1&255); }
function view(){ const u=Buffer.from(st.renderRgb565Base64(),'base64'); const sz=st.logicalSize(); return {sz, at:(x,y)=>u[(y*sz.w+x)*2]|(u[(y*sz.w+x)*2+1]<<8)}; }
const mad=[0,0x60,0xC0,0xA0], col=[0,0,0,80], row=[0,0,80,0], cx=[0,239,239,0], cy=[0,0,239,239];
for(let r=0;r<4;r++){ cfg({}); send(false,0x36); send(true,mad[r]); win(col[r],row[r],col[r],row[r]); send(false,0x2c); send(true,0xf8,0x00); const v=view(); CHECK(v.at(cx[r],cy[r])===0xf800,'rot'+r); }
cfg({}); send(false,0x3a); send(true,0x53); win(0,0,9,0); send(false,0x2c); send(true,0x0f,0x00,0x0f); CHECK(st.gram[0]===0x07e0 && st.gram[1]===0x001f,'12bit');
cfg({}); win(0,0,3,1); send(false,0x2c); send(true,0xf8,0,0xf8,0,0xf8,0); send(false,0x3c); send(true,0,0x1f,0,0x1f); CHECK(st.gram[3]===0x001f && st.gram[240]===0x001f,'ramwrc');
cfg({h:320}); send(false,0x33); send(true,0,0,1,64,0,0); send(false,0x37); send(true,0,40); CHECK(st.scrollLine(0)===40 && st.scrollLine(280)===0,'scroll');
cfg({controller:'st7735',w:128,h:128,xOff:2,yOff:1,winFixed:false}); send(false,0x36); send(true,0xC0); win(2,1,2,1); send(false,0x2c); send(true,0xf8,0); let v=view(); CHECK(v.at(127,127)===0xf800,'follow');
cfg({flip:1}); win(0,0,0,0); send(false,0x2c); send(true,0xf8,0); v=view(); CHECK(v.at(239,0)===0xf800,'flip');
cfg({bl:5, blLow:true}); win(0,0,0,0); send(false,0x2c); send(true,0xf8,0); st.onPinLevels(1n<<5n); st.blOnAt=-1e9; v=view(); CHECK(v.at(0,0)===0,'bl off'); st.onPinLevels(0n); v=view(); CHECK(v.at(0,0)===0xf800,'bl on');
cfg({}); st.gramRandom = true; st.gramSeed = 0x7F7135; st.reset(); CHECK(st.powerOnPixel(5, 7) === 46879 && st.gram[7 * 240 + 5] === 46879 && st.gram[0] === 64882, 'power-on noise matches C');
st.gramSeed = 1; CHECK(st.powerOnPixel(239, 319) === 62241, 'seed 1'); st.gramRandom = false;
console.log(`tft_web: ${fails ? 'FAIL' : 'PASS'} (${fails} failures)`);
process.exit(fails ? 1 : 0);
