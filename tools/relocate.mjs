#!/usr/bin/env node
// Rebuild a flash image around bad sectors: node tools/relocate.mjs IN.bin OUT.bin --bad 0x31000,0x35000 [--from 0x80000] [--elf FILE.elf] [--entries indirect-trace.txt] [--exec exec-trace.txt] [--shift [--auto [--seconds 4] [--emu-args "..."]] [--guess-starts] [--reads flash-read-trace.txt] [--align 0x4000]]
// IN.bin is the flash contents from offset 0 (a merged image); see gui/relocate.js for what is and is not handled.
import { readFileSync, writeFileSync } from 'node:fs';
import { createRequire } from 'node:module';
const { relocate, shift, filterExec, parseElfFunctions } = createRequire(import.meta.url)('../gui/relocate.js');
const a = process.argv.slice(2);
const opt = n => { const i = a.indexOf(n); return i >= 0 ? a[i + 1] : undefined; };
if (a.length < 4 || !opt('--bad')) { console.error('usage: relocate.mjs IN.bin OUT.bin --bad 0x31000,0x35000 [--from 0x80000] [--elf FILE.elf] [--entries indirect-trace.txt] [--exec exec-trace.txt] [--shift [--auto [--seconds 4] [--emu-args "..."]] [--guess-starts] [--reads flash-read-trace.txt] [--align 0x4000]]'); process.exit(2); }
const bad = opt('--bad').split(/[,\s]+/).filter(Boolean).map(t => parseInt(t, 16));
const from = opt('--from') ? parseInt(opt('--from'), 16) : undefined;
const funcs = opt("--elf") ? parseElfFunctions(new Uint8Array(readFileSync(opt("--elf")))) : undefined;
let autoReads;
if (process.argv.includes('--auto')) {      // run the image in the emulator ourselves to get the code map and the pointers it loads
  const { spawnSync } = await import('node:child_process');
  const { mkdtempSync } = await import('node:fs'); const { tmpdir } = await import('node:os');
  const d = mkdtempSync(tmpdir() + '/relocate-');
  const extra = (opt('--emu-args') || '').split(/\s+/).filter(Boolean);
  const emu = new URL('../build/esp8266emu', import.meta.url).pathname;
  spawnSync(emu, ['--flash', a[0], '--flash-size', '4194304', '--speed', '0', '--max-seconds', opt('--seconds') || '4', '--quiet', '--no-stdin',
    '--exec-trace', d + '/x.txt', '--flash-read-trace', d + '/r.txt', ...extra], { stdio: 'ignore', timeout: 300000 });
  a.push('--exec', d + '/x.txt', '--reads', d + '/r.txt');
}
let execList;
if (opt('--exec')) {
  const base = readFileSync(opt('--exec'), 'utf8').split(/\s+/).filter(Boolean).map(x => parseInt(x, 16));
  try {   // FILE.from (written by --exec-trace) lets us drop code reached only through garbage returns
    const pairs = readFileSync(opt('--exec') + '.from', 'utf8').split('\n').filter(Boolean).map(l => l.split(' ').map(x => parseInt(x, 16)));
    const img = new Uint8Array(readFileSync(a[0]));
    const bad0 = new Set(filterExec(img, pairs).map(String));
    const dropped = pairs.filter(([o]) => !bad0.has(String(o))).map(([o]) => o);
    const dset = new Set(dropped);
    execList = base.filter(o => !dset.has(o));
    if (dropped.length) console.log(`ignored ${dropped.length} instruction(s) reached only through a return that no call explains`);
  } catch (e) { execList = base; }
}
const r = (process.argv.includes('--shift') ? shift : relocate)(new Uint8Array(readFileSync(a[0])), bad, { freeFrom: from, funcs, exec: execList, objectStarts: opt('--reads') ? [...new Set(readFileSync(opt('--reads'), 'utf8').split('\n').filter(Boolean).map(l => parseInt(l.split(' ')[2], 16)).filter(v => v >= 0x40210000 && v < 0x40200000 + 0x100000 && !(v & 1)).map(v => v - 0x40200000))] : undefined, align: opt('--align') ? Number(opt('--align')) : undefined, guessStarts: process.argv.includes('--guess-starts'), entries: opt("--entries") ? readFileSync(opt("--entries"), "utf8").split(/\s+/).filter(Boolean).map(x => parseInt(x, 16)) : undefined });
writeFileSync(a[1], r.image);
for (const m of r.moves) console.log(m.shifted ? `0x${m.from.toString(16)}: sector left unused, contents now at 0x${m.to.toString(16)}` : `0x${m.from.toString(16)} -> 0x${m.to.toString(16)}: ${m.patched} pointer(s) patched`);
for (const w of r.warnings) console.log('warning: ' + w);
console.log(`wrote ${a[1]} (${r.image.length} bytes)`);
