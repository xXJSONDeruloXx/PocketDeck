// The App Store build tells Steam's pages that the session is restricted, whatever Steam itself says; the usual build passes on what Steam says.
const fs = require('node:fs'), vm = require('node:vm'), assert = require('node:assert/strict');
const source = fs.readFileSync(process.argv[2] || 'app/steam-web.js', 'utf8')
  .replace('  const on = {\n    BrowserCreate', '  window.clients = browsers; window.functions = functions; window.register = register;\n  const on = {\n    BrowserCreate');
function run(restricted) {
  const pending = [];
  const host = {
    btoa, atob, TextEncoder, TextDecoder, Event, addEventListener() {}, setInterval() {}, clearInterval() {}, setTimeout(f) { pending.push(f); },
    webkit: { messageHandlers: { host: { postMessage() {} } } },
    document: { body: { style: {}, appendChild() {} }, createElement: () => ({ style: {}, remove() {} }) },
  };
  host.window = host.top = host;
  host.__restricted = restricted;
  vm.runInNewContext(source, host);
  host.__host([[3, 0, btoa('\x72\x01x')]]);
  const [b] = host.clients.values(), heard = [], other = [];
  host.register(b, 'SteamClient.RemotePlay.RegisterForRestrictedSessionChanges', 2);
  host.register(b, 'SteamClient.RemotePlay.RegisterForSettingsChanges', 2);
  const before = host.functions.size;
  b.client.RemotePlay.RegisterForRestrictedSessionChanges((on) => heard.push(on));
  assert.equal(host.functions.size, before + 1, 'Steam gets the function too');
  pending.splice(0).forEach((f) => f());
  [...host.functions.values()].at(-1).run(false);  // what Steam says without a stream
  b.client.RemotePlay.RegisterForSettingsChanges((v) => other.push(v));
  [...host.functions.values()].at(-1).run('same');
  assert.deepEqual(other, ['same']);
  return heard;
}
assert.deepEqual(run(1), [true, true]);
assert.deepEqual(run(0), [false]);
assert.deepEqual(run(undefined), [false]);
console.log('store: ok');
