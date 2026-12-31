// Run the complete page helper with a local host and two controlled browser frames.
const fs = require('node:fs'), vm = require('node:vm'), assert = require('node:assert/strict');
const messages = [], timers = new Set(), pending = [], frames = [];
const host = {
  btoa, atob, TextEncoder, TextDecoder, Event, addEventListener() {},
  webkit: { messageHandlers: { host: { postMessage: m => messages.push(m) } } },
  setInterval(f) { timers.add(f); return f; }, clearInterval(f) { timers.delete(f); },
  setTimeout(f) { pending.push(f); },
  document: {
    body: { style: {}, appendChild(frame) { frame.isConnected = true; } },
    createElement() {
      const frame = { style: {}, remove() { this.isConnected = false; } };
      frames.push(frame);
      return frame;
    },
  },
};
host.window = host.top = host;
const source = fs.readFileSync(process.argv[2] || 'app/steam-web.js', 'utf8');
vm.runInNewContext(source.replace('  const on = {\n    BrowserCreate', '  window.clients = browsers;\n  const on = {\n    BrowserCreate'), host);
const create = () => host.__host([[3, 0, btoa('\x72\x01x')]]);
const remove = id => host.__host([[6, id, '']]);
const counts = [0, 0];
create(); create();
for (const [id, b] of host.clients) {
  const v = b.client.BrowserView.Create();
  v.SetBounds(0, 0, 300, 200);
  v.SetVisible(true);
  if (id === 1) v.SetFocus(true);
  b.client.Input.RegisterForControllerInputMessages(() => counts[id - 1]++);
  b.client.Input.RegisterForControllerAnalogInputMessages(() => counts[id - 1]++);
}
const dispatch = () => { host.__controller(0, 1); host.__controller(0, 1, 2, 3); };
const destroys = () => messages.filter(m => m.do === 'destroy').map(m => m.view);
dispatch();
assert.deepEqual(counts, [2, 2]);
remove(1); remove(1);
dispatch(); host.__type(65, 'A', 'a');
pending.splice(0).forEach(f => f());
console.log('controller calls', counts, 'destroyed', destroys(), 'connected', frames.map(f => !!f.isConnected));
assert.deepEqual(counts, [2, 4]);
assert.deepEqual(destroys(), [1]);
assert.deepEqual(frames.map(f => !!f.isConnected), [false, true]);
assert.equal(messages.some(m => m.do === 'type' || m.cmd === 96), false);
assert.equal(timers.size, 1);
host.clients.get(2).client.Window.Close();
remove(2); dispatch();
assert.equal(messages.filter(m => m.cmd === 96).length, 1);
assert.deepEqual(destroys(), [1, 2]);
assert.deepEqual(counts, [2, 4]);
assert.equal(timers.size, 0);
