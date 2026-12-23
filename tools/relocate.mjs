#!/usr/bin/env node
// Rebuild a flash image around bad sectors: node tools/relocate.mjs IN.bin OUT.bin --bad 0x31000,0x35000 [--from 0x80000] [--elf FILE.elf] [--entries indirect-trace.txt] [--exec exec-trace.txt] [--shift [--guess-starts] [--align 0x4000]]
// IN.bin is the flash contents from offset 0 (a merged image); see gui/relocate.js for what is and is not handled.
import { readFileSync, writeFileSync } from 'node:fs';
import { createRequire } from 'node:module';
const { relocate, shift, filterExec, parseElfFunctions } = createRequire(import.meta.url)('../gui/relocate.js');
const a = process.argv.slice(2);
const opt = n => { const i = a.indexOf(n); return i >= 0 ? a[i + 1] : undefined; };
if (a.length < 4 || !opt('--bad')) { console.error('usage: relocate.mjs IN.bin OUT.bin --bad 0x31000,0x35000 [--from 0x80000] [--elf FILE.elf] [--entries indirect-trace.txt] [--exec exec-trace.txt] [--shift [--guess-starts] [--align 0x4000]]'); process.exit(2); }
const bad = opt('--bad').split(/[,\s]+/).filter(Boolean).map(t => parseInt(t, 16));
const from = opt('--from') ? parseInt(opt('--from'), 16) : undefined;
const funcs = opt("--elf") ? parseElfFunctions(new Uint8Array(readFileSync(opt("--elf")))) : undefined;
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
const r = (process.argv.includes('--shift') ? shift : relocate)(new Uint8Array(readFileSync(a[0])), bad, { freeFrom: from, funcs, exec: execList, align: opt('--align') ? Number(opt('--align')) : undefined, guessStarts: process.argv.includes('--guess-starts'), entries: opt("--entries") ? readFileSync(opt("--entries"), "utf8").split(/\s+/).filter(Boolean).map(x => parseInt(x, 16)) : undefined });
writeFileSync(a[1], r.image);
for (const m of r.moves) console.log(m.shifted ? `0x${m.from.toString(16)}: sector left unused, contents now at 0x${m.to.toString(16)}` : `0x${m.from.toString(16)} -> 0x${m.to.toString(16)}: ${m.patched} pointer(s) patched`);
for (const w of r.warnings) console.log('warning: ' + w);
console.log(`wrote ${a[1]} (${r.image.length} bytes)`);
