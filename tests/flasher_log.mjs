import assert from 'node:assert/strict';
import { readFileSync } from 'node:fs';
import vm from 'node:vm';

// Exercise the real zero-build flasher's log code with a tiny DOM stub.
// No Web Serial hardware, browser, or npm dependencies required.
const html = readFileSync(new URL('../gui/flasher.html', import.meta.url), 'utf8');
const source = html.slice(html.indexOf('  // Use one text node'), html.indexOf('  function setStatus('));
assert(source.includes('function log('));
function button(pressed = 'false') {
  return {
    pressed, listeners: {}, textContent: '',
    getAttribute() { return this.pressed; },
    setAttribute(name, value) { this.pressed = value; },
    addEventListener(name, fn) { this.listeners[name] = fn; },
    click() { return this.listeners.click?.(); },
    focus() {}
  };
}
const controls = Object.fromEntries(['autoScrollLogBtn', 'timestampLogBtn', 'clearLogBtn',
  'copyLogBtn', 'saveLogBtn', 'logFeedback'].map(id => [id, button(id === 'autoScrollLogBtn' ? 'true' : 'false')]));
let time = new Date(2026, 11, 23, 6, 7, 8, 9).getTime();
class TestDate extends Date { constructor(...args) { super(...(args.length ? args : [time])); } }
let textNode, copied, downloaded, filename, blob, revoked = false, fallbackCopy = false;
const logEl = {
  scrollHeight: 300,
  scrollTop: 0,
  appendChild(node) { textNode = node; }
};
const document = {
  createTextNode(data) { return { data, appendData(s) { this.data += s; } }; },
  createElement(tag) {
    if (tag === 'a') return { click() { downloaded = blob; filename = this.download; }, remove() {} };
    return { style: {}, setAttribute() {}, select() { copied = this.value; }, remove() {} };
  },
  body: { appendChild() {} },
  execCommand(command) { fallbackCopy = command === 'copy'; return fallbackCopy; }
};
const navigator = { clipboard: { async writeText(text) { copied = text; } } };
const context = vm.createContext({
  ...controls, logEl, document, navigator, Date: TestDate, Blob,
  URL: { createObjectURL(value) { blob = value; return 'blob:test'; }, revokeObjectURL() { revoked = true; } },
  setTimeout: fn => fn()
});
vm.runInContext(source, context);
const { log, logFilename } = context;
assert.equal(logFilename(), 'esplog_20261223_060708_009.txt');
assert.equal(controls.saveLogBtn.textContent, 'Save ' + logFilename());
log('UART ');
log('one', true);
log(' two\r', true);
log('\n', true);
assert.equal(textNode.data, 'UART \none two\r\n');
assert.equal(logEl.scrollTop, 300);
controls.autoScrollLogBtn.click();
logEl.scrollTop = 10;
controls.timestampLogBtn.click();
log('par', true);
time += 1000;
log('tial\r', true);
log('\nsecond\n\nthird', true);
assert.equal(textNode.data, 'UART \none two\r\n[06:07:08.009] partial\r\n[06:07:09.009] second\n\n[06:07:09.009] third');
assert.equal(logEl.scrollTop, 10);
assert.equal(logFilename(), 'esplog_20261223_060708_009.txt');
controls.timestampLogBtn.click();
log(' tail\nnext', true);
assert(textNode.data.endsWith('third tail\nnext'));
controls.autoScrollLogBtn.click();
assert.equal(logEl.scrollTop, 300);
await controls.copyLogBtn.click();
assert.equal(copied, textNode.data);
navigator.clipboard.writeText = async () => { throw Error('denied'); };
await controls.copyLogBtn.click();
assert(fallbackCopy);
assert.equal(copied, textNode.data);
controls.saveLogBtn.click();
assert.equal(filename, logFilename());
assert.equal(await downloaded.text(), textNode.data);
assert(revoked);
controls.clearLogBtn.click();
assert.equal(textNode.data, '');
assert.equal(logFilename(), 'esplog_20261223_060709_009.txt');
assert.equal(controls.logFeedback.textContent, '');
controls.timestampLogBtn.click();
log('after clear');
assert.equal(textNode.data, '[06:07:09.009] after clear\n');
console.log('PASS: flasher serial log timestamps, split CRLF, toggles, copy/fallback, download, clear-time filename');
