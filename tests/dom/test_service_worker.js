// Service workers (docs/service-worker-api.js): install to control, fetch,
// XMLHttpRequest and an image through the worker, messages both ways, and
// what is refused. The worker is tests/test_app/sw_test.js.
const until = (pred, ms = 15000) => {
    const end = Date.now() + ms;
    while (!pred() && Date.now() < end) { advanceTime(16); wallSleep(2); }
    return pred();
};
const settle = (promise, what) => {
    let out = null;
    promise.then((value) => { out = { value }; }, (error) => { out = { error }; });
    assert(until(() => out), what + ' settles');
    return out;
};
const get = (promise, what) => {
    const r = settle(promise, what);
    assert(!('error' in r), what + ': ' + (r.error && r.error.name + ' ' + r.error.message));
    return r.value;
};
const refused = (promise, name, what) => {
    const r = settle(promise, what);
    assert(r.error && r.error.name === name, what + ' is a ' + name + ', got ' +
           (r.error ? r.error.name + ' ' + r.error.message : 'success'));
};

const sw = navigator.serviceWorker;
for (const r of get(sw.getRegistrations(), 'what an earlier run left')) get(r.unregister(), 'unregister it');
get(caches.delete('sw-test'), 'and its cache');

refused(sw.register('no_such_worker.js'), 'TypeError', 'a missing script');
refused(sw.register('https://example.com/sw.js'), 'SecurityError', 'a script from elsewhere');
refused(sw.register('a/b.js', { scope: '/' }), 'SecurityError', "a scope above the script's folder");
assert(get(sw.getRegistration(), 'getRegistration') === undefined, 'nothing is registered');

// ---- to control
let changes = 0;
sw.addEventListener('controllerchange', () => { changes++; });
const reg = get(sw.register('sw_test.js'), 'register');
assert(reg instanceof ServiceWorkerRegistration && reg.scope === 'bro://app/', 'the scope: ' + reg.scope);
assert(get(sw.ready, 'ready') === reg, 'ready is the registration');
assert(until(() => sw.controller), 'the worker claims the page');
assert(until(() => reg.active && reg.active.state === 'activated'), 'activated');
assert(sw.controller === reg.active && changes === 1 && reg.waiting === null && reg.installing === null, 'one worker');
assert(sw.controller.scriptURL === 'bro://app/sw_test.js', sw.controller.scriptURL);
assert(get(sw.getRegistration(), 'getRegistration') === reg, 'the same object');
assert(get(sw.register('sw_test.js'), 'register again') === reg && get(reg.update(), 'update') === reg, 'nothing has changed');

// ---- loads
const kept = get(fetch('sw-made/kept.txt'), 'fetch');
assert(kept.ok && kept.headers.get('x-from') === 'cache' && get(kept.text(), 'text') === 'kept', 'from the cache');
const echo = get(fetch('sw-made/echo', { method: 'POST', body: 'hi there' }), 'POST');
assert(echo.status === 201 && get(echo.text(), 'text') === 'POST hi there', 'the body goes along');
refused(fetch('sw-made/broken'), 'TypeError', 'a worker that rejects');
const passed = get(fetch('style.css'), 'a file it lets pass');
assert(passed.ok && get(passed.text(), 'text') === require('fs').readFileSync(bro.app.dir + '/style.css', 'utf8'), 'the file itself');

const xhr = new XMLHttpRequest();
let loaded = false;
xhr.onloadend = () => { loaded = true; };
xhr.open('GET', 'sw-made/kept.txt');
xhr.send();
assert(until(() => loaded) && xhr.status === 200 && xhr.responseText === 'kept', 'XMLHttpRequest: ' + xhr.status);

const img = new Image();
let shown = null;
img.onload = () => { shown = 'load'; };
img.onerror = () => { shown = 'error'; };
img.src = 'sw-made/box.svg';
assert(until(() => shown) && shown === 'load' && img.naturalWidth === 7, 'an image: ' + shown + ' ' + img.naturalWidth);

// ---- messages
let heard = null;
sw.onmessage = (e) => { heard = e; };
const channel = new MessageChannel();
let byPort = null;
channel.port1.onmessage = (e) => { byPort = e.data; };
sw.controller.postMessage({ n: 1 }, [channel.port2]);
assert(until(() => heard && byPort), 'the worker answers');
assert(heard.data.said.n === 1 && heard.data.clients === 1 && heard.data.type === 'window' &&
       heard.data.url.startsWith('bro://app/') && heard.source === sw.controller, JSON.stringify(heard.data));
assert(byPort === 'by port', 'and by the port it was sent');

// ---- the end: it controls this page until the page goes
assert(get(reg.unregister(), 'unregister') === true, 'unregistered');
assert(get(sw.getRegistration(), 'getRegistration') === undefined, 'gone');
get(caches.delete('sw-test'), 'clean up');
console.log('service worker ok');
