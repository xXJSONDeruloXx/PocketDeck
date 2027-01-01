// The page side of Valve's web helper. Runs in the outer page; every Steam browser and window is a same-origin frame.
// Steam registers its SteamClient functions by name; calls, promises and callbacks travel as Valve's own protobufs.
(() => {
  if (window.top !== window) {
    // Inside a frame: take the SteamClient made for this browser before the page's own scripts run.
    const own = window.frameElement?.__browser;
    if (own) window.parent.__adopt(window, own);
    return;
  }
  const CMD = {
    BrowserCreate: 3, BrowserRemove: 6, ExecuteJavaScript: 18, JSExecuteCallback: 33, JSExecutePromise: 34, JSRaiseException: 35,
    JSRegisterMethod: 36, JSReleaseCallback: 37, PopupCreated: 43, PostURL: 45, Reload: 46, SetCookie: 56, SetForceDeviceScaleFactors: 58, SetLocalFileRequestMapping: 60, SetUIMode: 80,
    BrowserCreateResponse: 91, BrowserReady: 93, BrowserResized: 94, FinishedRequest: 102, JSMethodCall: 113, PopupHTMLWindow: 124,
    Close: 96, BringWindowToFront: 90, HideWindow: 108, ShowWindow: 139, SetForegroundWindow: 132,
  };
  const names = Object.fromEntries(Object.entries(CMD).map(([k, v]) => [v, k]));
  const KIND = { FUNCTION: 1, CALLBACK: 2, PROMISE: 3 };
  const native = (m) => window.webkit.messageHandlers.host.postMessage(m);
  // Steam's own login lines name the account.
  const run = (w, code) => { try { w.eval(code); } catch (e) { problem('script: ' + (e.stack || e)); } };
  const log = (text) => { if (!/Login: On/.test(text)) native({ log: String(text).slice(0, 600) }); };

  // ---- protobuf
  const utf8 = new TextDecoder(), toUtf8 = new TextEncoder();
  const fromB64 = (s) => Uint8Array.from(atob(s), (c) => c.charCodeAt(0));
  const toB64 = (u) => { let s = ''; for (let i = 0; i < u.length; i += 8192) s += String.fromCharCode(...u.subarray(i, i + 8192)); return btoa(s); };
  function read(u) {
    const f = {};
    let p = 0;
    const varint = () => { let v = 0n, s = 0n; for (;;) { const b = u[p++]; v |= BigInt(b & 127) << s; if (b < 128) return v; s += 7n; } };
    while (p < u.length) {
      const tag = Number(varint()), n = tag >> 3, wire = tag & 7;
      let v;
      if (wire === 0) v = varint();
      else if (wire === 1) { v = u.slice(p, p + 8); p += 8; }
      else if (wire === 5) { v = u.slice(p, p + 4); p += 4; }
      else { const len = Number(varint()); v = u.subarray(p, p + len); p += len; }
      (f[n] ??= []).push(v);
    }
    return f;
  }
  const str = (v) => (v ? utf8.decode(v[0]) : '');
  const num = (v) => (v ? Number(v[0]) : 0);
  class Writer {
    parts = [];
    varint(v) { let n = BigInt.asUintN(64, BigInt(v)); const o = []; do { let b = Number(n & 127n); n >>= 7n; if (n) b |= 128; o.push(b); } while (n); this.parts.push(o); return this; }
    int(field, v) { return this.varint(field << 3).varint(v); }
    double(field, v) { this.varint((field << 3) | 1); this.parts.push(new Uint8Array(new Float64Array([v]).buffer)); return this; }
    bytes(field, u) { this.varint((field << 3) | 2).varint(u.length); this.parts.push(u); return this; }
    string(field, s) { return this.bytes(field, toUtf8.encode(s)); }
    done() {
      const out = new Uint8Array(this.parts.reduce((n, p) => n + p.length, 0));
      let at = 0;
      for (const p of this.parts) { out.set(p, at); at += p.length; }
      return out;
    }
  }
  const send = (cmd, browser, w) => native({ cmd, browser, body: toB64(w.done()) });

  // ---- values
  const functions = new Map();
  let nextFunction = 1;
  const keep = (entry) => { functions.set(nextFunction, entry); return nextFunction++; };
  // Buffers must be made by the frame's own window: Steam's code checks them with instanceof.
  function toValue(u, win) {
    const f = read(u);
    if (f[1]) return f[1][0] !== 0n;
    if (f[2]) return Number(BigInt.asIntN(32, f[2][0]));
    if (f[3]) return Number(f[3][0]);
    if (f[4]) return new DataView(f[4][0].buffer, f[4][0].byteOffset).getFloat64(0, true);
    if (f[5]) return utf8.decode(f[5][0]);
    if (f[12]) { const b = new win.Uint8Array(f[12][0].length); b.set(f[12][0]); return b.buffer; }
    if (num(f[8])) return win.Array.from(f[9] || [], (x) => toValue(x, win));
    if (num(f[10])) return Object.fromEntries((f[11] || []).map((p) => { const q = read(p); return [str(q[1]), q[2] ? toValue(q[2][0], win) : null]; }));
    return null;
  }
  const isBuffer = (v) => /ArrayBuffer\]$/.test(Object.prototype.toString.call(v));
  function fromValue(v, seen, owner) {
    const w = new Writer();
    if (typeof v === 'boolean') w.int(1, v ? 1 : 0);
    else if (typeof v === 'number') {
      if (Number.isInteger(v) && v >= -2147483648 && v <= 2147483647 && !Object.is(v, -0)) w.int(2, v);
      else if (Number.isInteger(v) && v > 0 && v <= 4294967295) w.int(3, v);
      else w.double(4, v);
    } else if (typeof v === 'string') w.string(5, v);
    else if (typeof v === 'bigint') w.string(5, String(v));
    else if (typeof v === 'function') { const id = keep({ owner, run: v }); seen?.push(id); w.int(6, id); }
    else if (v == null) { /* an empty value is null */ }
    else if (isBuffer(v)) w.bytes(12, new Uint8Array(v));
    else if (ArrayBuffer.isView(v)) w.bytes(12, new Uint8Array(v.buffer, v.byteOffset, v.byteLength));
    else if (Array.isArray(v) || typeof v.length === 'number') { w.int(8, 1); for (const x of Array.from(v)) w.bytes(9, fromValue(x, seen, owner)); }
    else {
      w.int(10, 1);
      for (const [k, x] of Object.entries(v)) w.bytes(11, new Writer().string(1, k).bytes(2, fromValue(x, seen, owner)).done());
    }
    return w.done();
  }

  // ---- SteamClient
  const browsers = new Map(); // browser number -> { frame, client, methods, name }
  const calls = (window.__calls = {});
  const errors = (window.__errors = []);
  // Steam's setting for the size of its interface. Steam works it out for the screen it is told of, so it is always told the same one: at its automatic
  // size the page is as wide as the app made it, and any other size is measured against that.
  let full, scale = 1;
  const screenSize = () => (full ??= [innerWidth, innerHeight]);
  const tellScreen = (id) => {
    const [wide, tall] = screenSize();
    send(CMD.BrowserResized, id, new Writer().int(1, id).double(2, 0).double(3, 0).double(4, wide).double(5, tall).int(6, 1)
      .double(7, 1).double(8, 1).string(9, 'iPhone').int(10, wide).int(11, tall));
  };
  const setScale = (to) => {
    const [wide, tall] = screenSize(), meta = document.querySelector?.('meta[name=viewport]');
    to /= Math.sqrt(wide * tall / (1280 * 800));
    if (!meta || !(to > 0.2 && to < 5) || Math.abs(to - scale) < 0.005) return;
    const first = (meta.__first ??= Number(/initial-scale=([0-9.]+)/.exec(meta.content)[1])), zoom = (first * to).toFixed(5);
    scale = to;
    meta.content = `width=${Math.round(wide / to)},initial-scale=${zoom},minimum-scale=${zoom},maximum-scale=${zoom},user-scalable=no`;
    for (const v of views.values()) v.move();
    log(`interface at ${to.toFixed(3)} of its automatic size`);
  };
  const screenInfo = () => ({
    nUsableLeft: 0, nUsableTop: 0, nUsableWidth: innerWidth, nUsableHeight: innerHeight,
    nFullLeft: 0, nFullTop: 0, nFullWidth: innerWidth, nFullHeight: innerHeight,
    flHorizontalScale: 1, flVerticalScale: 1, strDisplayName: 'iPhone',
  });
  // What Valve's helper answers itself, without asking Steam.
  const LOCAL = `Browser.AddWordToDictionary Browser.ClearAllBrowsingData Browser.ClearHistory Browser.CloseDevTools Browser.GetBrowserID
    Browser.GetSpellingSuggestions Browser.GetSteamBrowserID Browser.HideCursorUntilMouseEvent Browser.InspectElement Browser.NotifyUserActivation
    Browser.OpenDevTools Browser.Paste Browser.RemoveAllBackstackEntries Browser.ReplaceMisspelling Browser.RestartJSContext
    Input.EnableControllerAnalogInputMessages Input.RegisterForControllerAnalogInputMessages Input.RegisterForControllerInputMessages
    Input.RegisterForKeyboardDeviceChanges Input.RegisterForTouchMenuInputMessages Input.RegisterForTouchMenuMessages
    Input.RegisterForUIVisualization OpenVR.SetOverlayInteractionAffordance OpenVR.TriggerOverlayHapticEffect
    Browser.SetBackgroundThrottlingDisabled Browser.SetPendingFilePath Browser.SetTouchGesturesToCancel Browser.StartDownload
    BrowserView.Create BrowserView.CreatePopup BrowserView.Destroy BrowserView.PostMessageToParent BrowserView.RegisterForMessageFromParent
    Window.BringToFront Window.Close Window.DefaultMonitorHasFullscreenWindow Window.GetDefaultMonitorDimensions Window.GetMousePositionDetails
    Window.GetWindowDetails Window.GetWindowDimensions Window.GetWindowRestoreDetails Window.HideWindow Window.IsWindowMaximized
    Window.IsWindowMinimized Window.MarkLastFocused Window.Minimize Window.MoveTo Window.MoveToLocation Window.PositionWindowRelative
    Window.ProcessShuttingDown Window.ResizeTo Window.RestoreWindowSizeAndPosition Window.SetComposition Window.SetHideOnClose
    Window.SetKeyFocus Window.SetMaxSize Window.SetMinSize Window.SetModal Window.SetResizeGrip Window.SetWindowFlashing Window.SetWindowIcon
    Window.ShowWindow Window.ToggleFullScreen Window.ToggleMaximize _internal.BInGpuFallbackMode _internal.GetBrowserProcessDetails
    _internal.GetDisplayScaleFactors _internal.IsDebuggingEnabled _internal.RequestDisableGpu _internal.SetDevMode
    _internal.SetForceDeviceScaleFactor _internal.SetRightToLeftMode`.split(/\s+/);
  // The controller, from MenuPad.m
  const buttons = new Set(), sticks = new Set();
  let analog = 0;
  const listener = (all, browser, f) => { const l = { browser, f }; all.add(l); return { unregister() { all.delete(l); } }; };
  window.__controller = (...message) => {
    for (const l of [...(message.length > 3 ? sticks : buttons)]) try { l.f(...message); } catch (e) { problem('controller: ' + (e.stack || e)); }
  };
  const absorb = () => new Proxy({}, { get: (t, k) => (k === 'then' || typeof k === 'symbol' ? undefined : (t[k] ??= () => undefined)) });
  const local = {
    'Browser.GetBrowserID': (b) => b,
    'Input.RegisterForControllerInputMessages': (b, f) => listener(buttons, b, f),
    'Input.RegisterForControllerAnalogInputMessages': (b, f) => listener(sticks, b, f),
    'Input.EnableControllerAnalogInputMessages': (b, on) => { analog += on ? 1 : -1; native({ analog: analog > 0 }); },
    'Browser.GetSteamBrowserID': (b) => b,
    'BrowserView.Create': (b, o) => createView(b, o),
    'BrowserView.Destroy': (b, v) => v?.__end?.(),
    'BrowserView.CreatePopup': () => ({ strCreateURL: 'about:blank', browserView: absorb() }),
    'Window.GetDefaultMonitorDimensions': async () => screenInfo(),
    'Window.GetWindowDimensions': async () => ({ x: 0, y: 0, width: innerWidth, height: innerHeight }),
    'Window.GetWindowRestoreDetails': async () => '',
    'Window.IsWindowMaximized': async () => true,
    'Window.IsWindowMinimized': async () => false,
    'Window.DefaultMonitorHasFullscreenWindow': async () => false,
    'Window.Close': (b) => closeBrowser(b),
    'Window.HideWindow': (b) => show(b, false),
    'Window.ShowWindow': (b) => show(b, true),
    'Window.BringToFront': (b) => raise(b),
    '_internal.BInGpuFallbackMode': () => false,
    '_internal.IsDebuggingEnabled': () => false,
    '_internal.GetDisplayScaleFactors': async () => ({ flDisplayScaleFactor: 1, flBrowserScaleFactor: 1 }),
    '_internal.GetBrowserProcessDetails': async () => ({}),
  };
  // ---- web sites inside Steam's pages, see BrowserView.m
  const views = new Map();
  let nextView = 1, watching = 0, typesTo = null;
  function createView(browser, o = {}) {
    const id = nextView++, listeners = new Map();
    const tell = (what, ...a) => native({ view: id, do: what, with: a });
    const v = { browser: o.parentPopupBrowserID ?? browser, tell, listeners, shown: false, bounds: null, steamUrl: null, back: false, forward: false };
    v.emit = (name, ...a) => { for (const f of [...(listeners.get(name) || [])]) try { f(...a); } catch (e) { problem(`view ${name}: ` + (e.stack || e)); } };
    v.move = () => { if (v.bounds) tell('bounds', ...v.bounds.map((n) => n * scale), scale); };
    views.set(id, v);
    tell('create', o.strUserAgentIdentifier || 'Valve Steam Client', o.strInitialURL || 'about:blank');
    log(`view ${id} created: ${o.strName || ''}`);
    const focus = (on) => {
      if (!views.has(id) || (typesTo === v) === on) return;
      typesTo = on ? v : null;
      setTimeout(() => { if (views.has(id)) v.emit('focus-changed', on); }, 0);
    };
    v.destroy = () => {
      if (!views.delete(id)) return;
      if (typesTo === v) typesTo = null;
      listeners.clear();
      v.steamUrl = null;
      tell('destroy');
    };
    const own = {
      on(name, f) { if (!listeners.has(name)) listeners.set(name, new Set()); listeners.get(name).add(f); },
      off(name, f) { listeners.get(name)?.delete(f); },
      LoadURL: (url) => tell('load', String(url)), ReplaceURL: (url) => tell('replace', String(url)),
      Reload: () => tell('reload'), GoBack: () => tell('back'), GoForward: () => tell('forward'),
      CanGoBackward: () => v.back, CanGoForward: () => v.forward,
      SetVisible(on) { v.shown = !!on; tell('visible', v.shown); if (!on) focus(false); watch(); },
      SetBounds(x, y, w, h) { v.bounds = [x, y, w, h]; v.move(); watch(); },
      GetBounds: () => { const [x, y, width, height] = v.bounds || [0, 0, 0, 0]; return { x, y, width, height }; },
      SetFocus: (on) => focus(!!on),
      PostMessage: (name, text) => tell('message', String(name), String(text ?? '')),
      AddHeader: (name, value) => tell('header', String(name), String(value)),
      SetSteamURLCallback: (f) => { v.steamUrl = f; },
      DialogResponse: (yes) => tell('answer', !!yes),
      __end() { v.destroy(); watch(); },
    };
    // The rest, such as Glass or a keyboard in VR, has no meaning here.
    return new Proxy(own, { get: (t, k) => (k === 'then' || typeof k === 'symbol' ? undefined : (t[k] ??= () => undefined)) });
  }
  window.__view = (id, name, ...a) => {
    const v = views.get(id);
    if (!v) return;
    if (name === 'can-go-back-forward-changed') [v.back, v.forward] = a;
    if (name === 'steam-url') {
      if (!v.steamUrl?.(a[0])) browsers.get(v.browser)?.client.URL?.ExecuteSteamURL?.(a[0]);
      return;
    }
    if (name === 'store') { v.emit('new-tab', a[0], true); return; }  // as a page that is to open, which Steam looks at first
    if (name === 'new-tab' && !v.listeners.get('new-tab')?.size) { v.tell('load', a[0]); return; }
    // With nobody to ask, the page must not wait for ever.
    if (/-dialog$/.test(name) && !v.listeners.get(name)?.size) { v.tell('answer', false); return; }
    v.emit(name, ...a);
  };
  // Where a site shows, Steam's page has an empty box of the same size. The app is told where nothing that can be seen is over that box, for the touches.
  const COLUMNS = 20, ROWS = 12;
  const look = () => {
    for (const v of views.values()) {
      if (!v.shown || !v.bounds) continue;
      const [x, y, w, h] = v.bounds, frame = browsers.get(v.browser)?.frame, d = frame?.contentDocument;
      // HideWindow hides the frame, even if its BrowserView is still shown.
      // Revoke its hit area immediately and rescan normally when shown again.
      if (!d || frame.style?.visibility === 'hidden') {
        const closed = '0'.repeat(COLUMNS * ROWS);
        if (v.holes !== closed) { v.holes = closed; v.tell('holes', closed, COLUMNS); }
        continue;
      }
      // A box can occur at all 240 points. Cache only for this synchronous scan.
      const known = new Map(), matches = new Map();
      const same = (e) => {
        if (!matches.has(e)) {
          const r = e.getBoundingClientRect();
          matches.set(e, Math.abs(r.x - x) + Math.abs(r.y - y) + Math.abs(r.width - w) + Math.abs(r.height - h) < 2);
        }
        return matches.get(e);
      };
      const empty = (e) => {
        if (known.has(e)) return known.get(e);
        const c = d.defaultView.getComputedStyle(e);
        const is = /^(DIV|SPAN|SECTION)$/.test(e.tagName) && /^(transparent|rgba[(].*, 0[)])$/.test(c.backgroundColor) && c.backgroundImage === 'none'
          && ![...e.childNodes].some((n) => n.nodeType === 3 && n.data.trim());
        known.set(e, is);
        return is;
      };
      let holes = '';
      for (let j = 0; j < ROWS; j++) for (let i = 0; i < COLUMNS; i++) {
        const px = x + (i + 0.5) * w / COLUMNS, py = y + (j + 0.5) * h / ROWS;
        let open = false;
        if (document.elementFromPoint(px, py) === frame) for (const e of d.elementsFromPoint(px, py)) { if (same(e)) { open = true; break; } if (!empty(e)) break; }
        holes += open ? '1' : '0';
      }
      if (holes !== v.holes) { v.holes = holes; v.tell('holes', holes, COLUMNS); }
    }
  };
  const watch = () => {
    const any = [...views.values()].some((v) => v.shown && v.bounds);
    if (any === !!watching) return;
    if (any) watching = setInterval(look, 150); else { clearInterval(watching); watching = 0; }
    clear();
  };
  const place = (client, name, f) => {
    const path = name.replace(/^SteamClient[.]/, '').split('.');
    const last = path.pop();
    path.reduce((o, k) => (o[k] ??= {}), client)[last] = f;
  };
  function invoke(browser, name, kind, args, owner) {
    calls[name] = (calls[name] || 0) + 1;
    // Steam has a state for a session that may not sell anything, such as Steam Link on an iPhone: its own pages then close the store.
    if (window.__restricted && name.endsWith('RemotePlay.RegisterForRestrictedSessionChanges') && typeof args[0] === 'function') {
      const f = args[0];
      args = [() => f(true), ...args.slice(1)];
      setTimeout(() => f(true), 0);
    }
    const used = [];
    const values = args.map((a) => fromValue(a, used, owner));
    let result;
    if (kind === KIND.PROMISE)
      result = new Promise((resolve, reject) => {
        // Steam takes a promise as an object with two functions and calls one of them once.
        const ids = [];
        const once = (settle) => (...a) => { for (const id of ids) functions.delete(id); settle(...a); };
        const pair = { resolve: once(resolve), reject: once(reject) };
        for (const k of ['resolve', 'reject']) ids.push(keep({ owner, run: pair[k], ...pair, waiting: k === 'resolve' && name }));
        const w = new Writer().int(10, 1);
        ['resolve', 'reject'].forEach((k, i) => w.bytes(11, new Writer().string(1, k).bytes(2, new Writer().int(6, ids[i]).done()).done()));
        values.push(w.done());
      });
    const w = new Writer().int(1, browser).int(2, browser).string(3, name);
    for (const v of values) w.bytes(4, v);
    send(CMD.JSMethodCall, browser, w);
    if (kind !== KIND.CALLBACK) return result;
    return { unregister() {
      for (const id of used.splice(0)) {
        functions.delete(id);
        send(CMD.JSReleaseCallback, browser, new Writer().int(1, browser).int(2, browser).int(3, id));
      }
    } };
  }
  // A window starts with what its opener has, and a call of such a function goes out as the opener's, until Steam registers it for the window too.
  const register = (b, name, kind, by = b.id) => {
    const had = b.methods.get(name);
    if (had && (had.by === b.id || by !== b.id)) return;
    b.methods.set(name, { kind, by });
    place(b.client, name, (...args) => invoke(by, name, kind, args, b.id));
  };
  function newBrowser(id, name, frame) {
    const b = { id, name, frame, client: {}, methods: new Map() };
    for (const n of LOCAL) place(b.client, n, (...a) => { calls[n] = (calls[n] || 0) + 1; return (local[n] || (() => (/RegisterFor/.test(n) ? { unregister() {} } : undefined)))(id, ...a); });
    browsers.set(id, b);
    return b;
  }

  // ---- Steam's local sockets, carried by the app
  const sockets = new Map();
  let nextSocket = 1;
  const socketClass = (w) => class extends w.EventTarget {
    static CONNECTING = 0; static OPEN = 1; static CLOSING = 2; static CLOSED = 3;
    CONNECTING = 0; OPEN = 1; CLOSING = 2; CLOSED = 3;
    readyState = 0; bufferedAmount = 0; binaryType = 'blob'; protocol = ''; extensions = '';
    onopen = null; onmessage = null; onclose = null; onerror = null;
    constructor(url) {
      super();
      this.url = String(url);
      this.id = nextSocket++;
      sockets.set(this.id, this);
      native({ ws: this.id, open: this.url });
    }
    emit(e) { this['on' + e.type]?.call(this, e); this.dispatchEvent(e); }
    got(kind, data) {
      if (kind === 'open') { this.readyState = 1; this.emit(new w.Event('open')); return; }
      if (kind === 'close') {
        if (this.readyState === 3) return;
        const failed = this.readyState === 0;
        this.readyState = 3;
        sockets.delete(this.id);
        if (failed) this.emit(new w.Event('error'));
        this.emit(new w.CloseEvent('close', { code: failed ? 1006 : 1000, wasClean: !failed }));
        return;
      }
      const bytes = w.Uint8Array.from(atob(data), (c) => c.charCodeAt(0));
      const value = kind === 'text' ? utf8.decode(bytes) : this.binaryType === 'arraybuffer' ? bytes.buffer : new w.Blob([bytes]);
      this.emit(new w.MessageEvent('message', { data: value }));
    }
    send(d) {
      const text = typeof d === 'string';
      const u = text ? toUtf8.encode(d) : isBuffer(d) ? new Uint8Array(d) : new Uint8Array(d.buffer, d.byteOffset, d.byteLength);
      native({ ws: this.id, data: toB64(u), text });
    }
    close() { if (this.readyState < 2) { native({ ws: this.id, close: true }); this.got('close'); } }
  };
  window.__ws = (id, kind, data) => sockets.get(id)?.got(kind, data);

  // ---- frames
  const addIdle = (w) => {
    w.requestIdleCallback ??= (run) => w.setTimeout(() => run({ didTimeout: false, timeRemaining: () => 10 }), 1);
    w.cancelIdleCallback ??= (id) => w.clearTimeout(id);
  };
  const prepare = (w) => {
    addIdle(w);
    const Local = socketClass(w), Web = w.WebSocket;
    w.WebSocket = new Proxy(Web, {
      construct: (t, [url, ...rest]) => (/^ws:[/][/](localhost|127[.]0[.]0[.]1)[:/]/.test(url) ? new Local(url) : new Web(url, ...rest)),
    });
    for (const side of ['width', 'height', 'availWidth', 'availHeight'])
      Object.defineProperty(w.screen, side, { configurable: true, get: () => (/width/i.test(side) ? innerWidth : innerHeight) });
    quiet(w);
    Object.defineProperty(w, 'devicePixelRatio', { configurable: true, get: () => 1 });  // or Steam takes pictures three times as large
    // Chromium's ways with a finger: a list that lets touches through is still scrolled by what stands in it.
    // WebKit passes such a list over, so it takes them (see pans), and a tap between its parts goes to what is behind, in click.
    const sheet = w.CSSStyleSheet && new w.CSSStyleSheet();
    sheet?.replaceSync?.(`.ReactVirtualized__Grid { animation: __pans 1ms } @keyframes __pans { from { outline-color: transparent } }
      [data-pans] { pointer-events: auto !important } [data-pans] > * { pointer-events: none }`);
    w.addEventListener('animationstart', (e) => {
      if (e.animationName === '__pans' && w.getComputedStyle(e.target).pointerEvents === 'none') e.target.dataset.pans = '';
    }, true);
    const plain = () => {
      if (!w.document?.documentElement) return;
      w.document.documentElement.style.webkitTextSizeAdjust = '100%';
      const all = w.document.adoptedStyleSheets;
      if (sheet && all && ![...all].includes(sheet)) w.document.adoptedStyleSheets = [...all, sheet];
    };
    plain();
    w.addEventListener('DOMContentLoaded', plain);
    setTimeout(plain, 1000);
  };
  const newFrame = (id, layer) => {
    const f = document.createElement('iframe');
    f.__browser = id;
    f.style.cssText = `position:fixed;inset:0;width:100%;height:100%;border:0;z-index:${layer}`;
    return f;
  };
  const note = (w, name) => {
    w.addEventListener('error', (e) => problem(name + ': ' + ((e.error ? e.error.message + ' ' + e.error.stack : e.message) || e.target?.src || e.target?.href)), true);
    w.addEventListener('unhandledrejection', (e) => problem(name + ' rejected: ' + (e.reason?.stack ? e.reason.message + ' ' + e.reason.stack : e.reason)));
  };
  // WebKit leaves the padding of an absolutely placed box out of a picture's percentage height, Chromium counts it.
  // Steam's covers sit in boxes that are all padding, already stretched by top and bottom, so the padding can go.
  const unsquash = (w) => w.document.addEventListener('load', ({ target: i }) => {
    const box = i.parentElement;
    if (i.tagName !== 'IMG' || !box?.offsetHeight || i.offsetHeight) return;
    const c = w.getComputedStyle(box);
    if (c.position !== 'absolute' || !parseFloat(c.paddingTop) || w.getComputedStyle(i).position !== 'absolute') return;
    const tall = box.offsetHeight;
    box.style.paddingTop = '0';
    if (box.offsetHeight !== tall) box.style.paddingTop = '';
  }, true);
  let lines = 0;
  const listen = (w) => {
    unsquash(w);
    for (const level of ['log', 'warn', 'error', 'info', 'debug']) {
      const own = w.console[level];
      w.console[level] = function (...a) {
        if (level === 'debug') { if (a.length === 1 && /^(composition|keyboard|gamescope|gamescope-kept|own-game|volume) /.test(a[0])) native({ said: a[0] }); return own.apply(this, a); }
        if (lines++ < 150) log(`${level}: ` + a.map((x) => (typeof x === 'string' ? x : x?.stack ? x.message + ' @ ' + x.stack.slice(0, 160) : JSON.stringify(x)?.slice(0, 200) || '')).join(' ').slice(0, 420));
        return own.apply(this, a);
      };
    }
  };
  const problem = (t) => { errors.push(t); if (errors.length <= 40) log('page error ' + t); };
  let top = 100, nextBrowser = 1;
  const raise = (id) => { const f = browsers.get(id)?.frame; if (f) f.style.zIndex = ++top; };
  const show = (id, on) => { const f = browsers.get(id)?.frame; if (f) f.style.visibility = on ? '' : 'hidden'; };
  function closeBrowser(id, fromSteam = false) {
    const b = browsers.get(id);
    if (!b) return;
    browsers.delete(id);
    for (const all of [buttons, sticks]) for (const l of all) if (l.browser === id) all.delete(l);
    if (!fromSteam) {
      b.frame.contentWindow?.dispatchEvent(new Event('beforeunload'));
      b.frame.contentWindow?.dispatchEvent(new Event('unload'));
    }
    // A popup can route calls through its opener. Their callbacks still belong to the popup.
    for (const [key, entry] of functions) if (entry.owner === id) functions.delete(key);
    if (own === b) own = null;
    b.frame.onload = null;
    for (const v of views.values()) if (v.browser === id) v.destroy();
    watch();
    b.frame.remove();
    if (!fromSteam) send(CMD.Close, id, new Writer().int(1, id));
  }

  window.__adopt = (w, id) => {
    const b = browsers.get(id);
    if (!b) return;
    w.SteamClient = b.client;
    prepare(w);
    note(w, b.name || 'browser ' + id);
    listen(w);
    if (b.url?.startsWith('https://steamloopback.host/')) { own = b;  // a window has no address of its own
      run(w, window.__own); }
    w.open = (url, name, features) => openPopup(id, url, name, features);
  };
  function openPopup(parent, url, name, features) {
    const id = nextBrowser++;
    const f = newFrame(id, ++top);
    const b = newBrowser(id, name || '', f);
    for (const [n, { kind, by }] of browsers.get(parent)?.methods || []) register(b, n, kind, by);
    document.body.appendChild(f);
    const w = f.contentWindow;
    window.__adopt(w, id);
    w.close = () => closeBrowser(id);
    const q = new URLSearchParams(String(url).split('?')[1] || '');
    const wide = innerWidth, tall = innerHeight;
    log(`window ${id} opened: ${name} flags ${q.get('createflags')}`);
    send(CMD.PopupHTMLWindow, parent, new Writer().int(1, parent).string(2, String(url || 'about:blank')).int(3, 0).int(4, 0)
      .int(5, wide).int(6, tall).int(7, id).int(8, 1).string(9, name || '').int(12, Number(q.get('createflags')) || 0));
    setTimeout(() => { w.postMessage('popup-created', '*'); if (browsers.get(id) === b) tellScreen(id); }, 0);
    return w;
  }

  // ---- messages from Steam
  const load = (b, url) => {
    if (!url || url === b.url) return;
    b.url = url;
    log(`browser ${b.id} loads ${url.split('?')[0]}`);
    b.frame.src = url;
    if (!b.frame.isConnected) document.body.appendChild(b.frame);
    b.frame.onload = () => { native({ seen: true }); send(CMD.FinishedRequest, b.id, new Writer().int(1, b.id).string(2, url).string(3, b.frame.contentDocument?.title || '')); };
  };
  const windowOf = (f, id) => (browsers.get(num(f[1])) || browsers.get(id))?.frame.contentWindow || window;
  const on = {
    BrowserCreate(f) {
      const id = nextBrowser++;
      const b = newBrowser(id, '', newFrame(id, id));
      log(`browser ${id} created, type ${num(f[10])}`);
      send(CMD.BrowserCreateResponse, id, new Writer().int(1, id).int(2, num(f[1])));
      send(CMD.BrowserReady, id, new Writer().int(1, id));
      if (f[14]) setTimeout(() => { if (browsers.get(id) === b) load(b, str(f[14])); }, 300);
    },
    BrowserRemove(f, id) { closeBrowser(id, true); },
    PostURL(f, id) { const b = browsers.get(id); if (b) load(b, str(f[2])); },
    Reload(f, id) { browsers.get(id)?.frame.contentWindow.location.reload(); },
    ExecuteJavaScript(f, id) { browsers.get(id)?.frame.contentWindow?.eval(str(f[2])); },
    JSRegisterMethod(f, id) { const b = browsers.get(id || num(f[1])); if (b) register(b, str(f[2]), num(f[3])); },
    JSExecuteCallback(f, id) { functions.get(num(f[3]))?.run(...(f[4] || []).map((v) => toValue(v, windowOf(f, id)))); },
    JSExecutePromise(f, id) {
      const p = functions.get(num(f[3]));
      if (!p?.resolve) return;
      if (f[4]) p.reject(str(f[4]));
      else p.resolve(f[5] ? toValue(f[5][0], windowOf(f, id)) : undefined);
    },
    // Steam takes the screen only once it knows that this is its big picture, and that can be after the window is there
    SetUIMode() { for (const b of browsers.values()) if (!b.url) tellScreen(b.id); },
    SetForceDeviceScaleFactors(f) { if (f[2]) setScale(new DataView(f[2][0].buffer, f[2][0].byteOffset).getFloat64(0, true)); },
    SetCookie(f) { native({ cookie: [str(f[1]), str(f[2]), str(f[3]), str(f[4]), num(f[5]), num(f[6]), num(f[7])] }); },
    JSReleaseCallback(f) { functions.delete(num(f[3])); },
    JSRaiseException(f) { problem('Steam: ' + str(f[3])); },
    SetLocalFileRequestMapping(f) {
      const routes = (f[4] || []).map(read).map((r) => {
        const a = r[5] ? read(r[5][0]) : {};
        return { url: str(r[1]), path: str(r[2]), remote: str(a[2]), spare: str(a[3]) };
      });
      native({ base: str(f[3]), routes });
    },
  };
  const unknown = {};
  window.__host = (list) => {
    for (const [cmd, browser, body] of list) {
      const name = names[cmd];
      if (!on[name]) { if (!(unknown[cmd] = (unknown[cmd] || 0) + 1, unknown[cmd] > 1)) log(`message ${cmd} for ${browser}, ${body.length * 0.75 | 0} bytes, not handled`); continue; }
      try { on[name](read(fromB64(body)), browser); } catch (e) { problem(name + ': ' + (e.stack || e)); }
    }
  };
  let own;  // the browser with Steam's own page
  window.__run = (code) => { const w = own?.frame.contentWindow; if (w) run(w, code); };
  // The app reads keyboards itself, for Steam and for games: what iOS would type as well is dropped, and so is iOS's own keyboard on the screen.
  const typed = new WeakSet();
  let stops = -Infinity;  // when a touch last stopped a gliding list
  window.__stops = () => { stops = performance.now(); };
  const quiet = (w) => {
    for (const t of ['keydown', 'keypress', 'keyup', 'beforeinput'])
      w.addEventListener(t, (e) => { if (e.isTrusted && !typed.has(w)) { e.preventDefault(); e.stopImmediatePropagation(); } }, true);
    w.addEventListener('focusin', (e) => { if (e.target.matches?.('input, textarea, [contenteditable]')) e.target.inputMode = 'none'; }, true);
    // The page gets the click of a tap from here. iOS gives none for a text field, and for whatever changes under a pointer it takes the first tap for a look.
    let from, since, scrolled = 0, corner;
    const click = (e) => {
      const to = e.changedTouches[0];
      let f = e.target;
      if (!from || stops > since - 300 || e.touches.length || Math.hypot(to.clientX - from.clientX, to.clientY - from.clientY) > 12) return;
      from = null;
      e.preventDefault();
      if (f.dataset?.pans === '') f = w.document.elementsFromPoint(to.clientX, to.clientY).find((x) => x !== f) || f;
      // When what was tapped goes away, WebKit looks for what is under a mouse that it takes to be in the corner. That was Steam's search field.
      if (!corner?.isConnected) {
        corner = w.document.createElement('div');
        corner.style.cssText = 'position:fixed;left:0;top:0;width:1px;height:1px;z-index:2147483647';
        w.document.documentElement.append(corner);
      }
      const tell = (type) => f.dispatchEvent(new w.MouseEvent(type, { bubbles: true, cancelable: true, composed: true, view: w, clientX: to.clientX, clientY: to.clientY, detail: 1 }));
      if (tell('mousedown')) f.closest('input, textarea, button, a[href], [tabindex], [contenteditable]')?.focus({ preventScroll: true });
      tell('mouseup');
      tell('click');
    };
    w.addEventListener('scroll', () => { scrolled = performance.now(); }, { capture: true, passive: true });
    w.addEventListener('touchstart', (e) => {
      since = performance.now();
      const { clientX, clientY } = e.touches[0];  // WebKit moves the touch itself along with the finger
      from = e.touches.length === 1 && since - scrolled > 100 ? { clientX, clientY } : null;  // a touch that stops a list is no tap
    }, { capture: true, passive: true });
    w.addEventListener('touchstart', (e) => { if (e.defaultPrevented) from = null; }, { passive: true });
    w.addEventListener('touchend', (e) => { if (edits(e.target, w)) click(e); }, { capture: true, passive: false });
    w.addEventListener('touchend', (e) => {
      const now = performance.now();
      if (!e.defaultPrevented && now - since < 500 && scrolled < since && e.target.closest && !e.target.closest('select, input[type=range], video, iframe')) click(e);
    }, { passive: false });
  };
  const edits =(e, w) => e instanceof w.HTMLTextAreaElement || (e instanceof w.HTMLInputElement && e.selectionStart !== null) || e.isContentEditable;
  // A key by Windows' number and its name, or a text, for the window in front
  window.__type = (code, key, text) => {
    if (typesTo) { typesTo.tell('type', code, key, text); return; }
    const front = [...browsers.values()].filter((b) => b.frame.isConnected && b.frame.style.visibility !== 'hidden').sort((a, b) => b.frame.style.zIndex - a.frame.style.zIndex)[0];
    const w = front?.frame.contentWindow, d = w?.document;
    if (!d) return;
    const at = d.activeElement || d.body;
    const tell = (type, more) => {
      const e = new w.KeyboardEvent(type, { key, code: text ? '' : key, bubbles: true, cancelable: true, composed: true, view: w });
      Object.defineProperties(e, { keyCode: { value: more }, which: { value: more } });
      return at.dispatchEvent(e);
    };
    const go = tell('keydown', code) && (!(text || code === 13) || tell('keypress', (text || '\r').codePointAt(0)));
    if (go) {
      typed.add(w);  // these make trusted events
      const line = at instanceof w.HTMLInputElement, field = edits(at, w);
      if (text) d.execCommand('insertText', false, text);
      else if (code === 8) d.execCommand('delete');
      else if (code === 46) d.execCommand('forwardDelete');
      else if (code === 13) { if (line) { at.dispatchEvent(new w.Event('change', { bubbles: true })); at.form?.requestSubmit(); } else if (field) d.execCommand('insertLineBreak'); else at.click?.(); }
      else if (code === 37 || code === 39) { if (field) w.getSelection().modify('move', code === 37 ? 'backward' : 'forward', 'character'); }
      typed.delete(w);
    }
    tell('keyup', code);
  };
  let night = null, over = false, shade;
  // Night mode. Over a game the page is partly clear, and a multiplying layer would cover the game: there the page is dimmed and tinted about as much.
  const dim = () => {
    const [r, g, b] = night ?? [1, 1, 1], on = !!night;
    if (!shade) {
      shade = document.createElement('div');
      shade.style.cssText = 'position:fixed;inset:0;pointer-events:none;mix-blend-mode:multiply;z-index:2147483647';
    }
    shade.style.background = `rgb(${[r, g, b].map((v) => Math.round(v * 255)).join(' ')})`;
    if (on && !over) document.body.append(shade); else shade.remove();
    document.body.style.height = '100vh';  // with a filter, the frames measure themselves by the body
    document.body.style.filter = on && over ? `sepia(${Math.min(1, Math.max(r, g, b) - Math.min(r, g, b)).toFixed(3)}) brightness(${((r + g + b) / 3).toFixed(3)})` : '';
  };
  window.__night = (colour) => { night = colour; dim(); };
  function clear() { document.body.style.background = over || watching ? 'transparent' : '#000'; }
  window.__over = (on) => { over = on; clear(); dim(); };  // over a game
  // For development: a script's answer as text
  window.__try = async (code) => { const w = own?.frame.contentWindow, r = await w.eval(code); return typeof r === 'string' ? r : JSON.stringify(r) ?? 'undefined'; };
  window.__status = () => JSON.stringify({
    browsers: [...browsers.values()].map((b) => [b.id, b.name, b.methods.size, (b.frame.contentDocument?.body?.innerText || '').slice(0, 160)]),
    calls: Object.keys(calls).length > 40 ? Object.keys(calls).length : calls,
    waiting: [...functions.values()].map((f) => f.waiting).filter(Boolean).slice(0, 40), errors: errors.length,
  });
  addEventListener('DOMContentLoaded', () => native({ ready: true }));
})();
