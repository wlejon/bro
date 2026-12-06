// A close of the app (the window's close button, Cmd+Q, the OS) fires a
// cancelable `beforeunload` at the window first; a listener that calls
// preventDefault() keeps the app open (Engine::pageAllowsClose). requestClose()
// is the headless stand-in for that click: it fires the event and answers
// whether the window would have closed.

assert(typeof requestClose === 'function', 'requestClose() is a headless global');
assert(requestClose() === true, 'with no listener the window closes, as it always has');

let seen = null;
const listen = (e) => { seen = e; };
window.addEventListener('beforeunload', listen);
assert(requestClose() === true, 'a listener that does not cancel lets it close');
assert(seen && seen.type === 'beforeunload', 'and was told');
assert(seen.cancelable === true, 'the event is cancelable');
assert(seen.isTrusted === true, 'and trusted');
assert(seen.target === window, 'fired at the window');
window.removeEventListener('beforeunload', listen);

const refuse = (e) => e.preventDefault();
window.addEventListener('beforeunload', refuse);
assert(requestClose() === false, 'preventDefault() keeps the app open');
assert(requestClose() === false, 'every time it is asked, not once');
window.removeEventListener('beforeunload', refuse);
assert(requestClose() === true, 'and with the listener gone it closes again');

window.onbeforeunload = (e) => { e.preventDefault(); };
assert(requestClose() === false, 'window.onbeforeunload cancels the same way');
window.onbeforeunload = null;
assert(requestClose() === true, 'and cleared, closes');

console.log('test_beforeunload_close: PASS');
