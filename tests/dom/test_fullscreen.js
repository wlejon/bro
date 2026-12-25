// The Fullscreen API (docs/fullscreen-api.js): an element over the whole
// window, the window under it, frames, and every way out.
const settle = (promise, what) => {
    let out = null;
    promise.then((value) => { out = { value }; }, (error) => { out = { error }; });
    assert(waitUntil(() => out), what + ' settles');
    return out;
};
const works = (promise, what) => {
    const r = settle(promise, what);
    assert(!r.error, what + ': ' + (r.error && r.error.message));
};
const refused = (promise, what) => {
    const r = settle(promise, what);
    assert(r.error instanceof TypeError, what + ' is a TypeError, got ' + (r.error ? r.error.name : 'success'));
};

const holder = document.createElement('div');
holder.innerHTML = '<div id="fs" style="position:absolute;left:30px;top:40px;width:50px;height:60px;margin:5px;transform:scale(2)">' +
    '<div id="fs-in">inner</div></div><dialog id="fs-dialog">d</dialog><div id="fs-pop" popover>p</div>';
document.body.appendChild(holder);
flush();
const el = document.getElementById('fs');
const inner = document.getElementById('fs-in');
const heard = [];
document.addEventListener('fullscreenchange', (e) => heard.push((e.target.id || e.target.nodeName) + ':' + (document.fullscreenElement ? document.fullscreenElement.id : '-')));
let errors = 0;
document.addEventListener('fullscreenerror', () => errors++);
const covers = (e) => {
    const r = e.getBoundingClientRect();
    return r.left === 0 && r.top === 0 && r.width === innerWidth && r.height === innerHeight;
};

assert(document.fullscreenEnabled === true && document.fullscreenElement === null, 'nothing yet');
assert(!bro.window.fullscreen, 'the test starts in a window');

// ---- in, one over the other, and out
const entering = el.requestFullscreen();
assert(document.fullscreenElement === el && heard.length === 0, 'at once, its event later');
works(entering, 'requestFullscreen');
assert(heard.join() === 'fs:fs', 'fullscreenchange at the element: ' + heard.join());
assert(bro.window.fullscreen, 'the window follows');
assert(el.matches(':fullscreen') && !inner.matches(':fullscreen'), ':fullscreen');
assert(covers(el), 'it covers the window: ' + JSON.stringify(el.getBoundingClientRect()));
assert(getComputedStyle(el, '::backdrop').backgroundColor === 'rgb(0, 0, 0)', 'over black');

works(inner.requestFullscreen(), 'a second');
assert(document.fullscreenElement === inner && el.matches(':fullscreen') && covers(inner), 'the inner one is on top');
works(document.exitFullscreen(), 'exitFullscreen');
assert(document.fullscreenElement === el && bro.window.fullscreen, 'back to the first');
works(document.exitFullscreen(), 'exitFullscreen');
assert(document.fullscreenElement === null && !bro.window.fullscreen, 'and out');
assert(!el.matches(':fullscreen') && el.offsetWidth === 50, 'its own size again: ' + el.offsetWidth);
assert(heard.join() === 'fs:fs,fs-in:fs-in,fs-in:fs,fs:-', heard.join());
refused(document.exitFullscreen(), 'exitFullscreen with nothing');

// ---- Escape, the window's own way out, and removal
works(el.requestFullscreen(), 'requestFullscreen');
keyDown('Escape'); keyUp('Escape');
assert(waitUntil(() => !document.fullscreenElement && !bro.window.fullscreen), 'Escape ends it');

works(el.requestFullscreen(), 'requestFullscreen');
advanceTime(16);
bro.window.fullscreen = false;
assert(waitUntil(() => !document.fullscreenElement), 'so does the window leaving it');

works(inner.requestFullscreen(), 'requestFullscreen');
heard.length = 0;
inner.remove();
assert(document.fullscreenElement === null, 'a removed element is not fullscreen');
assert(waitUntil(() => heard.length === 1 && !bro.window.fullscreen), 'the window follows');
assert(heard[0] === '#document:-', 'told at the document: ' + heard[0]);

// ---- the document element
works(document.documentElement.requestFullscreen(), 'the document element');
assert(document.documentElement.matches(':fullscreen') && bro.window.fullscreen, 'the page itself');
works(document.exitFullscreen(), 'exitFullscreen');

// ---- what is refused
errors = 0;
refused(document.createElement('div').requestFullscreen(), 'a detached element');
refused(document.getElementById('fs-dialog').requestFullscreen(), 'a dialog');
const pop = document.getElementById('fs-pop');
pop.showPopover();
refused(pop.requestFullscreen(), 'an open popover');
pop.hidePopover();
assert(errors === 3 && !document.fullscreenElement && !bro.window.fullscreen, 'each with fullscreenerror: ' + errors);

// ---- an element of a frame
const frame = document.createElement('iframe');
frame.setAttribute('src', 'realm_child');
frame.style.cssText = 'width: 200px; height: 100px';
holder.appendChild(frame);
flush();
const box = frame.contentWindow.document.querySelector('.box');
works(box.requestFullscreen(), "a frame's element");
assert(frame.contentWindow.document.fullscreenElement === box, "in the frame's document");
assert(document.fullscreenElement === frame && covers(frame), 'and the frame in the page');
works(document.exitFullscreen(), 'exitFullscreen');
assert(!document.fullscreenElement && !frame.contentWindow.document.fullscreenElement && !bro.window.fullscreen, 'both leave');

holder.remove();
console.log('fullscreen ok');
