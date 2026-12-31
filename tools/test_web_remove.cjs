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
vm.runInNewContext(source.replace('  const on = {\n    BrowserCreate', '  window.clients = browsers; window.functions = functions; window.register = register;\n  const on = {\n    BrowserCreate'), host);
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

// A popup may send through its opener. Only drop entries created by the closing window.
create(); create();
const root = host.clients.get(3), popup = host.clients.get(4);
const sent = messages.length;
let stale = 0, active = 0;
for (const b of [root, popup]) {
  host.register(b, 'Test.Subscribe', 2, 3);
  host.register(b, 'Test.Wait', 3, 3);
}
const sub = popup.client.Test.Subscribe({ nested: [() => stale++] });
popup.client.Test.Wait();
const live = root.client.Test.Subscribe(() => active++);
root.client.Test.Wait();
assert.ok(messages.slice(sent).every(m => m.browser === 3));
const ids = [...host.functions.keys()];
assert.equal(ids.length, 6);
remove(4); remove(4);
for (const id of [ids[0], ids[3]]) host.__host([[33, 3, btoa(String.fromCharCode(24, id))]]);
console.log('late callback, live callback, retained entries:', stale, active, host.functions.size);
assert.deepEqual([stale, active, host.functions.size], [0, 1, 3]);
host.__host([[34, 3, btoa(String.fromCharCode(24, ids[4]))]]);
assert.equal(host.functions.size, 1);
live.unregister(); live.unregister();
assert.equal(host.functions.size, 0);
root.client.Test.Wait();
root.client.Window.Close();
assert.equal(host.functions.size, 0);

// A deferred focus notification must not revive a view after its owner goes away.
create(); create();
const dead = host.clients.get(5).client.BrowserView.Create();
const survivor = host.clients.get(6).client.BrowserView.Create();
const events = [];
dead.on('focus-changed', () => events.push('stale'));
survivor.on('focus-changed', () => events.push('live'));
dead.SetFocus(true);
remove(5);
survivor.SetFocus(true);
dead.SetFocus(true);
dead.__end();
pending.splice(0).forEach(f => f());
host.__type(65, 'A', 'a');
const typed = messages.filter(m => m.do === 'type').map(m => m.view);
console.log('focus', events, 'typed', typed, 'destroyed', destroys());
assert.deepEqual(events, ['live']);
assert.deepEqual(typed, [4]);
assert.deepEqual(destroys(), [1, 2, 3]);
survivor.__end(); survivor.__end();
remove(6);
assert.deepEqual(destroys(), [1, 2, 3, 4]);
