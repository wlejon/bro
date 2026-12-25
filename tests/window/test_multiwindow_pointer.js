// Pointer events in a window of bro.window.open(): the main window's, each
// before its mouse event, with capture, a pen's data, coalesced and predicted
// points, and touch.

document.getElementById('root').innerHTML =
    '<div style="position:absolute;left:0;top:0;width:200px;height:200px"></div>';

let told = null;
window.addEventListener('message', (e) => { if (Array.isArray(e.data)) told = e.data; });
let leaked = 0;
for (const type of ['pointerdown', 'pointermove', 'pointerup', 'touchstart'])
    document.addEventListener(type, () => { ++leaked; });

const win = bro.window.open('multiwin_pointer', { width: 300, height: 200 });
flush();
assert(win.capture(), 'the page is there');

// What the page heard since the last call.
function heard() {
    told = null;
    win.postMessage('report', '*');
    assert(waitUntil(() => told !== null), 'the page answers');
    return told;
}
const names = (log) => log.map((e) => e.on + ':' + e.type).join(' ');
const find = (log, type) => log.find((e) => e.type === type);
heard();

// --- hover ------------------------------------------------------------------
mouseMove(20, 20, win.id);
let log = heard();
assert(names(log) === 'inner:pointerover inner:mouseover outer:pointerenter outer:mouseenter ' +
       'inner:pointerenter inner:mouseenter inner:pointermove inner:mousemove', names(log));
let e = find(log, 'pointermove');
assert(e.pointer && e.id === 1 && e.device === 'mouse' && e.primary && e.button === -1 && e.buttons === 0,
       JSON.stringify(e));
mouseMove(80, 20, win.id);
log = heard();
assert(names(log) === 'inner:pointerout inner:mouseout inner:pointerleave inner:mouseleave ' +
       'outer:pointerover outer:mouseover outer:pointermove outer:mousemove', names(log));

// --- a press, and a second button beside it -----------------------------------
mouseDown(80, 20, 0, win.id);
mouseDown(80, 20, 2, win.id);
mouseUp(80, 20, 2, win.id);
mouseUp(80, 20, 0, win.id);
log = heard().filter((x) => x.type !== 'click');
assert(names(log) === 'outer:pointerdown outer:mousedown outer:pointermove outer:mousedown ' +
       'outer:pointermove outer:mouseup outer:pointerup outer:mouseup', names(log));
assert(log[0].button === 0 && log[0].buttons === 1 && log[0].pressure === 0.5, JSON.stringify(log[0]));
assert(log[2].button === 2 && log[2].buttons === 3, 'the second button pressed: ' + JSON.stringify(log[2]));
assert(log[4].button === 2 && log[4].buttons === 1, 'and let go: ' + JSON.stringify(log[4]));
assert(log[6].button === 0 && log[6].buttons === 0, JSON.stringify(log[6]));

// --- capture ------------------------------------------------------------------
win.postMessage({ capture: 'other' }, '*');
heard();
mouseDown(200, 20, 0, win.id);
mouseMove(80, 20, win.id);
mouseMove(280, 180, win.id);  // over nothing
mouseUp(280, 180, 0, win.id);
log = heard();
assert(find(log, 'has').has === true, 'the element holds the pointer');
const moves = log.filter((x) => x.type === 'pointermove');
assert(moves.length === 2 && moves.every((m) => m.on === 'other'), 'it hears every move: ' + names(log));
assert(moves[0].offsetX === -70, 'placed in it: ' + moves[0].offsetX);
assert(log.filter((x) => x.type === 'pointerup' && x.on === 'other').length === 1, 'and the release: ' + names(log));
assert(find(log, 'lostpointercapture').on === 'other', 'which ends it');
mouseMove(80, 20, win.id);
assert(find(heard(), 'pointermove').on === 'outer', 'the next move is its own element\'s');

// --- a pen ----------------------------------------------------------------------
pointerReports('down', { x: 60, y: 20, time: 1000, pressure: 0.25, tiltX: 30 }, {}, win.id);
pointerReports('move', [
    { x: 70, y: 20, time: 1008, pressure: 0.3 },
    { x: 80, y: 20, time: 1016, pressure: 0.4 },
    { x: 90, y: 20, time: 1024, pressure: 0.5, tiltX: 10 },
], {}, win.id);
pointerReports('up', { x: 90, y: 20, time: 1030, pressure: 0 }, {}, win.id);
log = heard();
e = find(log, 'pointerdown');
assert(e.device === 'pen' && Math.abs(e.pressure - 0.25) < 0.01 && Math.abs(e.tiltX - 30) < 0.01, JSON.stringify(e));
e = find(log, 'pointermove');
assert(e.x === 90 && e.points === 3 && e.ahead > 0 && Math.abs(e.pressure - 0.5) < 0.01, JSON.stringify(e));

// --- touch ------------------------------------------------------------------------
win.postMessage({ capture: '' }, '*');
heard();
touchDown(1, 200, 30, 0.5, win.id);
touchUp(1, 200, 30, win.id);
log = heard();
assert(names(log) === 'other:pointerdown other:touchstart other:pointerup other:touchend ' +
       'other:mousedown other:mouseup other:click', 'a tap: ' + names(log));
assert(log[0].device === 'touch' && log[0].id >= 2 && log[0].primary && log[0].pressure === 0.5, JSON.stringify(log[0]));

// The main window's finger and this one's are apart, and their ids differ.
let mainId = 0;
document.addEventListener('pointerdown', (ev) => { mainId = ev.pointerId; }, { once: true });
leaked = 0;
touchDown(1, 100, 100);
assert(leaked === 2, 'the main window has its own, got ' + leaked);
leaked = 0;
touchDown(1, 170, 30, 1, win.id);
touchDown(2, 230, 30, 1, win.id);
touchMove(2, 240, 30, 1, win.id);
touchCancel(2, 240, 30, win.id);
touchUp(1, 170, 30, win.id);
touchUp(1, 100, 100);
log = heard();
const downs = log.filter((x) => x.type === 'pointerdown');
assert(downs.length === 2 && downs[0].primary && !downs[1].primary, JSON.stringify(downs));
assert(mainId >= 2 && downs.every((d) => d.id !== mainId), 'one count of ids: ' + mainId);
assert(find(log, 'gesturestart') && find(log, 'gestureend'), 'two fingers are a gesture: ' + names(log));
assert(find(log, 'pointercancel').on === 'other', names(log));

assert(leaked === 1, 'nothing of it reached the main window but its own pointerup, got ' + leaked);

const id = win.id;
win.close();
flush();
touchDown(1, 20, 20, 1, id);
pointerReports('move', { x: 20, y: 20 }, {}, id);
console.log('multiwindow pointer OK');
