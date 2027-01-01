// Steam's setting for the size of its interface: what Steam is told of the screen, and what its answer does to the page and to a web site in it.
const fs = require('node:fs'), vm = require('node:vm'), assert = require('node:assert/strict');
const messages = [], pending = [];
const meta = { content: 'width=1600,initial-scale=0.50000,minimum-scale=0.50000,maximum-scale=0.50000,user-scalable=no' };
const host = {
  btoa, atob, TextEncoder, TextDecoder, Event, addEventListener() {}, innerWidth: 1600, innerHeight: 800,
  webkit: { messageHandlers: { host: { postMessage: (m) => messages.push(m) } } },
  setInterval() {}, clearInterval() {}, setTimeout(f) { pending.push(f); },
  document: {
    body: { style: {}, appendChild(frame) { frame.isConnected = true; } }, querySelector: () => meta,
    createElement: () => ({ style: {}, remove() {} }),
  },
};
host.window = host.top = host;
const source = fs.readFileSync(process.argv[2] || 'app/steam-web.js', 'utf8');
vm.runInNewContext(source.replace('  const on = {', '  window.clients = browsers; window.commands = CMD;\n  const on = {'), host);
const { BrowserCreate, BrowserResized, SetForceDeviceScaleFactors, SetUIMode } = host.commands;
const own = Buffer.concat([Buffer.from([0x72, 1]), Buffer.from('x')]).toString('base64');
const resized = () => messages.splice(0).filter((m) => m.cmd === BrowserResized).map((m) => Buffer.from(m.body, 'base64'));
const double = (b, field) => { const at = b.indexOf((field << 3) | 1, field === 2 ? 2 : 2 + (field - 2) * 9); return b.readDoubleLE(at + 1); };
const scaleTo = (x) => {
  const b = Buffer.alloc(18); b[0] = 9; b.writeDoubleLE(1, 1); b[9] = 17; b.writeDoubleLE(x, 10);
  host.__host([[SetForceDeviceScaleFactors, 1, b.toString('base64')]]);
};

host.__host([[BrowserCreate ?? 3, 0, own]]);
const view = host.clients.get(1).client.BrowserView.Create();
view.SetBounds(0, 50, 1600, 700);
messages.length = 0;
host.__host([[SetUIMode, 4294967295, '']]);
let told = resized();
assert.equal(told.length, 1);
assert.deepEqual([double(told[0], 4), double(told[0], 5)], [1600, 800]);
assert.ok(told[0].includes('iPhone'));

const automatic = Math.sqrt(1600 * 800 / (1280 * 800));
const bounds = () => messages.splice(0).filter((m) => m.do === 'bounds').map((m) => JSON.stringify(m)).pop();
scaleTo(automatic);
assert.match(meta.content, /^width=1600,initial-scale=0[.]50000,/);
scaleTo(automatic * 2);
assert.match(meta.content, /^width=800,initial-scale=1[.]00000,minimum-scale=1[.]00000,maximum-scale=1[.]00000,/);
assert.match(bounds(), /0,100,3200,1400,2\b/);  // Steam measures the site in its own, now larger, pixels
host.innerWidth = 800; host.innerHeight = 400;
host.__host([[SetUIMode, 4294967295, '']]);
told = resized();
assert.deepEqual([double(told[0], 4), double(told[0], 5)], [1600, 800]);  // or the automatic size would follow the setting
for (const wrong of [0, -1, 100, NaN]) scaleTo(wrong);
assert.match(meta.content, /^width=800,/);
scaleTo(automatic);
assert.match(meta.content, /^width=1600,initial-scale=0[.]50000,/);
console.log('scale: ok');
