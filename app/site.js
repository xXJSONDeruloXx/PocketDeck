// What Steam's sites find in the place of Valve's helper, and what the app wants to know of any site. BrowserView.m fills in TRUSTED, WIDE and SCALE.
(() => {
  const tell = (m) => webkit.messageHandlers.view.postMessage(m);
  const steam = location.protocol === 'https:' && TRUSTED.some((d) => location.hostname === d || location.hostname.endsWith('.' + d));
  if (steam && self === top) {
    const listeners = [];
    const all = window.SteamClient || (window.SteamClient = {});
    all.BrowserView = {
      RegisterForMessageFromParent(f) { listeners.push(f); },
      PostMessageToParent(name, text) { tell({ name: String(name), text: String(text ?? '') }); },
    };
    Object.defineProperty(window, '__parent', { value: (name, text) => { for (const f of listeners) f(name, text); } });
  }
  const field = (e) => e instanceof HTMLTextAreaElement || (e instanceof HTMLInputElement && e.selectionStart !== null) || e?.isContentEditable;
  addEventListener('focusin', ({ target: e }) => {
    if (field(e)) e.inputMode = 'none';  // Steam shows its own keyboard
    tell({ focus: [e.name || e.id || '', field(e) ? (e.tagName === 'TEXTAREA' ? 'TEXTAREA' : 'INPUT') : e.tagName, e.type || (field(e) ? 'text' : ''), false, self === top] });
  }, true);
  addEventListener('focusout', () => tell({ focus: ['', '', '', false, self === top] }), true);
  // iOS keeps a tap on a text field for its own editing, and the page gets no click.
  let from;
  addEventListener('touchstart', (e) => { from = e.touches.length === 1 ? e.touches[0] : null; }, { capture: true, passive: true });
  addEventListener('touchend', (e) => {
    const f = e.target, to = e.changedTouches[0];
    if (!from || e.touches.length || !field(f) || Math.hypot(to.clientX - from.clientX, to.clientY - from.clientY) > 12) return;
    e.preventDefault();
    const say = (type) => f.dispatchEvent(new MouseEvent(type, { bubbles: true, cancelable: true, composed: true, view: window, clientX: to.clientX, clientY: to.clientY, detail: 1 }));
    if (say('mousedown')) f.focus();
    say('mouseup');
    say('click');
  }, { capture: true, passive: false });
  if (self !== top) return;
  // Steam's screen is wider than the phone's: the page is laid out for the place it has there, and seen smaller.
  let wide = WIDE, zoom = SCALE;
  const fit = () => {
    const text = `width=${wide},initial-scale=${zoom},minimum-scale=${zoom},maximum-scale=${zoom},user-scalable=no`;
    let all = document.querySelectorAll('meta[name=viewport i]');
    if (!all.length && document.documentElement) { const m = document.createElement('meta'); m.name = 'viewport'; (document.head || document.documentElement).append(m); all = [m]; }
    for (const m of all) if (m.content !== text) m.content = text;
  };
  fit();
  addEventListener('DOMContentLoaded', () => { document.documentElement.style.webkitTextSizeAdjust = '100%'; });
  new MutationObserver((l) => { if (l.some((m) => [...m.addedNodes].some((n) => n.nodeName === 'META' || n.nodeName === 'HEAD'))) fit(); }).observe(document, { childList: true, subtree: true });
  Object.defineProperty(window, '__wide', { value: (w, z) => { wide = w; zoom = z; fit(); } });
  let typing = false;
  for (const t of ['keydown', 'keypress', 'keyup', 'beforeinput'])
    addEventListener(t, (e) => { if (e.isTrusted && !typing) { e.preventDefault(); e.stopImmediatePropagation(); } }, true);
  Object.defineProperty(window, '__type', { value: (code, key, text) => {
    const at = document.activeElement || document.body;
    const say = (type, n) => {
      const e = new KeyboardEvent(type, { key, code: text ? '' : key, bubbles: true, cancelable: true, composed: true, view: window });
      Object.defineProperties(e, { keyCode: { value: n }, which: { value: n } });
      return at.dispatchEvent(e);
    };
    if (say('keydown', code) && (!(text || code === 13) || say('keypress', (text || '\r').codePointAt(0)))) {
      typing = true;
      if (text) document.execCommand('insertText', false, text);
      else if (code === 8) document.execCommand('delete');
      else if (code === 46) document.execCommand('forwardDelete');
      else if (code === 13) { if (at instanceof HTMLInputElement) { at.dispatchEvent(new Event('change', { bubbles: true })); at.form?.requestSubmit(); } else if (field(at)) document.execCommand('insertLineBreak'); else at.click?.(); }
      else if ((code === 37 || code === 39) && field(at)) getSelection().modify('move', code === 37 ? 'backward' : 'forward', 'character');
      typing = false;
    }
    say('keyup', code);
  } });
})();
