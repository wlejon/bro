// Wake lock, IdleDetector, the app's badge, screen.orientation and
// navigator.permissions (docs/presence-api.js).
const settle = (promise, what) => {
    let out = null;
    promise.then((value) => { out = { value }; }, (error) => { out = { error }; });
    assert(waitUntil(() => out), what + ' settles');
    return out;
};
const get = (promise, what) => {
    const r = settle(promise, what);
    assert(!r.error, what + ': ' + (r.error && r.error.message));
    return r.value;
};
const refused = (promise, name, what) => {
    const r = settle(promise, what);
    assert(r.error && r.error.name === name, what + ' is a ' + name + ', got ' + (r.error ? r.error.name : 'success'));
};

// ---- wake lock
assert(navigator.wakeLock instanceof WakeLock, 'navigator.wakeLock');
const first = get(navigator.wakeLock.request(), 'request');
const second = get(navigator.wakeLock.request('screen'), 'request');
assert(first instanceof WakeLockSentinel && first.type === 'screen' && first.released === false, 'a sentinel');
assert(__host.screenHeldAwake(), 'held');
let released = 0;
first.onrelease = () => released++;
get(first.release(), 'release');
get(first.release(), 'release again');
assert(first.released && released === 1, 'released once: ' + released);
assert(__host.screenHeldAwake(), 'the other still holds');
get(second.release(), 'release');
assert(!__host.screenHeldAwake(), 'let go with the last');
refused(navigator.wakeLock.request('system'), 'TypeError', 'another type');

// ---- the idle user
assert(get(IdleDetector.requestPermission(), 'requestPermission') === 'granted', 'granted');
const idle = new IdleDetector();
assert(idle.userState === null && idle.screenState === null, 'nothing until started');
refused(idle.start({ threshold: 1000 }), 'TypeError', 'too short a threshold');
const states = [];
idle.onchange = () => states.push(idle.userState + '/' + idle.screenState);
__host.setUserIdle(0, false);
const stop = new AbortController();
get(idle.start({ threshold: 60000, signal: stop.signal }), 'start');
refused(idle.start(), 'InvalidStateError', 'a second start');
assert(waitUntil(() => states.length === 1), 'the first state is told');
__host.setUserIdle(60000, false);
assert(waitUntil(() => states.length === 2), 'idle is told');
__host.setUserIdle(60000, true);
assert(waitUntil(() => states.length === 3), 'locked is told');
assert(states.join(' ') === 'active/unlocked idle/unlocked idle/locked', states.join(' '));
stop.abort();
assert(idle.userState === null, 'stopped');
__host.setUserIdle(0, false);
advanceTime(5000);
flush();
assert(states.length === 3, 'and quiet');
refused(idle.start({ signal: AbortSignal.abort() }), 'AbortError', 'stopped before it starts');

// ---- the badge
get(navigator.setAppBadge(5), 'setAppBadge');
assert(__host.appBadge() === 5, 'a count');
get(navigator.setAppBadge(), 'setAppBadge');
assert(__host.appBadge() === 'dot', 'a dot');
refused(navigator.setAppBadge(-1), 'TypeError', 'a negative count');
assert(__host.appBadge() === 'dot', 'which changes nothing');
get(navigator.setAppBadge(0), 'setAppBadge');
assert(__host.appBadge() === null, '0 takes it away');
get(navigator.setAppBadge(7), 'setAppBadge');
get(navigator.clearAppBadge(), 'clearAppBadge');
assert(__host.appBadge() === null, 'cleared');
const worker = new Worker(URL.createObjectURL(new Blob([
    'navigator.setAppBadge(3).then(() => navigator.permissions.query({ name: "camera" })).then((s) => postMessage(s.state));',
], { type: 'text/javascript' })));
let fromWorker = '';
worker.onmessage = (e) => { fromWorker = e.data; };
assert(waitUntil(() => fromWorker && __host.appBadge() === 3), 'a worker sets the same badge');
assert(['granted', 'denied', 'prompt'].includes(fromWorker), 'and asks for permissions: ' + fromWorker);
worker.terminate();
get(navigator.clearAppBadge(), 'clearAppBadge');

// ---- orientation
assert(screen.orientation instanceof ScreenOrientation && screen.orientation === screen.orientation, 'screen.orientation');
const portrait = screen.height > screen.width;
assert(screen.orientation.type === (portrait ? 'portrait-primary' : 'landscape-primary'), screen.orientation.type);
assert(screen.orientation.angle === (portrait ? 90 : 0), 'angle');
refused(screen.orientation.lock('portrait'), 'NotSupportedError', 'lock');
screen.orientation.unlock();

// ---- permissions
const status = get(navigator.permissions.query({ name: 'notifications' }), 'query');
assert(status instanceof PermissionStatus && status.name === 'notifications' && status.state === 'granted', 'notifications');
assert(status.onchange === null, 'onchange');
const granted = bro.app.permissions.granted.includes('mic');
const microphone = get(navigator.permissions.query({ name: 'microphone' }), 'query');
assert((microphone.state === 'granted') === granted, "what bro.app says of 'mic': " + microphone.state);
refused(navigator.permissions.query({ name: 'no-such-thing' }), 'TypeError', 'an unknown name');
refused(navigator.permissions.query(), 'TypeError', 'no descriptor');
console.log('presence ok');
