// requestPointerLock answers a promise, and a refusal is also told with
// pointerlockerror (docs/pointer-api.js).
const settle = (promise, what) => {
    let out = null;
    promise.then((value) => { out = { value }; }, (error) => { out = { error }; });
    assert(waitUntil(() => out), what + ' settles');
    return out;
};
const area = document.createElement('div');
area.style.cssText = 'position:fixed;inset:0';
document.body.appendChild(area);
flush();
mouseMove(100, 100);

let errors = 0;
document.addEventListener('pointerlockerror', () => errors++);

const r = settle(area.requestPointerLock(), 'requestPointerLock');
assert(!r.error && r.value === undefined && document.pointerLockElement === area, 'locked');
document.exitPointerLock();
assert(document.pointerLockElement === null, 'let go');

const detached = settle(document.createElement('div').requestPointerLock(), 'a detached element');
assert(detached.error && detached.error.name === 'WrongDocumentError', 'WrongDocumentError: ' + (detached.error && detached.error.name));
assert(document.pointerLockElement === null, 'nothing is locked');
assert(waitUntil(() => errors === 1), 'pointerlockerror');

area.remove();
console.log('pointer lock promise ok');
