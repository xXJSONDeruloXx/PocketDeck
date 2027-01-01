// What Steam's page hears of a touch: one click for a tap, nothing for a scroll, a long press, or a touch that the page used itself.
const fs = require('node:fs'), assert = require('node:assert/strict'), vm = require('node:vm');
const src = fs.readFileSync(process.argv[2] || 'app/steam-web.js', 'utf8');
const from = src.indexOf('  let stops =');
const page = {};
const quiet = vm.runInNewContext(src.slice(from, src.indexOf('  const edits =(e, w)', from)) + '\nquiet',
  { window: page, typed: new WeakSet(), edits: (e) => e.kind === 'text', performance: { now: () => now } });
let now = 1000, corners = 0;
const parts = [];  // [type, capture, handler]
quiet({
  addEventListener(type, f, how) { parts.push([type, how === true || !!how?.capture, f]); },
  document: { createElement: () => ({ style: {}, isConnected: false }), documentElement: { append(e) { corners++; e.isConnected = true; } } },
  MouseEvent: class { constructor(type) { this.type = type; } },
});
const element = (kind) => ({
  kind, heard: [], focused: 0,
  dispatchEvent(e) { this.heard.push(e.type); return true; },
  closest(what) { return what.startsWith('select') ? (kind === 'range' ? this : null) : this; },
  focus() { this.focused++; },
});
const send = (type, e, page) => {
  e.preventDefault = () => { e.defaultPrevented = true; };
  for (const [t, capture, f] of parts) if (t === type && capture) f(e);
  page?.(e);
  for (const [t, capture, f] of parts) if (t === type && !capture) f(e);
  return e;
};
const touch = (kind, { wait = 100, move = 0, start, end, during, fingers = 1 } = {}) => {
  const target = element(kind), at = { clientX: 50, clientY: 50 };
  now += 1000;
  send('touchstart', { target, touches: Array(fingers).fill(at) }, start);
  now += wait;
  during?.();
  now += 1;
  at.clientX += move;  // as WebKit does: it is the same touch all along
  const e = send('touchend', { target, touches: [], changedTouches: [at] }, end);
  return [target.heard.join(' '), !!e.defaultPrevented, target.focused];
};
const click = ['mousedown mouseup click', true, 1], none = ['', false, 0], used = (e) => e.preventDefault();
assert.deepEqual(touch('button'), click);
assert.deepEqual(touch('text'), click);
assert.deepEqual(touch('text', { wait: 900 }), click);
assert.deepEqual(touch('button', { wait: 600 }), none);
assert.deepEqual(touch('button', { move: 40 }), none);
assert.deepEqual(touch('button', { fingers: 2 }), none);
assert.deepEqual(touch('range'), none);
assert.deepEqual(touch('button', { start: used }), none);
assert.deepEqual(touch('button', { end: used }), ['', true, 0]);
assert.deepEqual(touch('button', { during: () => send('scroll', {}) }), none);
now += 1000; send('scroll', {}); now -= 950;
assert.deepEqual(touch('button'), none);  // it stopped a list that was still moving
assert.deepEqual(touch('button', { during: () => page.__stops() }), none);  // and so did this one, as iOS says
assert.deepEqual(touch('button'), click);
assert.equal(corners, 1);
console.log('taps: ok');
