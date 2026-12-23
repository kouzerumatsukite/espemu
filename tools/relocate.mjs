#!/usr/bin/env node
// Rebuild a flash image around bad sectors: node tools/relocate.mjs IN.bin OUT.bin --bad 0x31000,0x35000 [--from 0x80000] [--elf FILE.elf] [--entries indirect-trace.txt] [--exec exec-trace.txt]
// IN.bin is the flash contents from offset 0 (a merged image); see gui/relocate.js for what is and is not handled.
import { readFileSync, writeFileSync } from 'node:fs';
import { createRequire } from 'node:module';
const { relocate, parseElfFunctions } = createRequire(import.meta.url)('../gui/relocate.js');
const a = process.argv.slice(2);
const opt = n => { const i = a.indexOf(n); return i >= 0 ? a[i + 1] : undefined; };
if (a.length < 4 || !opt('--bad')) { console.error('usage: relocate.mjs IN.bin OUT.bin --bad 0x31000,0x35000 [--from 0x80000] [--elf FILE.elf] [--entries indirect-trace.txt] [--exec exec-trace.txt]'); process.exit(2); }
const bad = opt('--bad').split(/[,\s]+/).filter(Boolean).map(t => parseInt(t, 16));
const from = opt('--from') ? parseInt(opt('--from'), 16) : undefined;
const funcs = opt("--elf") ? parseElfFunctions(new Uint8Array(readFileSync(opt("--elf")))) : undefined;
const r = relocate(new Uint8Array(readFileSync(a[0])), bad, { freeFrom: from, funcs, exec: opt('--exec') ? readFileSync(opt('--exec'), 'utf8').split(/\s+/).filter(Boolean).map(x => parseInt(x, 16)) : undefined, entries: opt("--entries") ? readFileSync(opt("--entries"), "utf8").split(/\s+/).filter(Boolean).map(x => parseInt(x, 16)) : undefined });
writeFileSync(a[1], r.image);
for (const m of r.moves) console.log(`0x${m.from.toString(16)} -> 0x${m.to.toString(16)}: ${m.patched} pointer(s) patched`);
for (const w of r.warnings) console.log('warning: ' + w);
console.log(`wrote ${a[1]} (${r.image.length} bytes)`);
