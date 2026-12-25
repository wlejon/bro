// A pen's pressure, tilt, eraser and barrel button, the reports behind one
// pointermove (getCoalescedEvents), and where the pointer is about to be
// (getPredictedEvents), from reports given as the window system gives them.

var root = document.getElementById('root');
root.innerHTML = '<div id="a" style="position:absolute;left:20px;top:10px;width:400px;height:300px"></div>';
flush();
var a = document.getElementById('a');

var log = [];
['pointerover', 'pointerenter', 'pointerdown', 'pointermove', 'pointerup', 'mousedown', 'mousemove', 'mouseup']
    .forEach(function (t) { a.addEventListener(t, function (e) { log.push(e); }); });
function take(type) {
    var found = log.filter(function (e) { return e.type === type; });
    assert(found.length === 1, 'one ' + type + ' (got ' + found.length + ')');
    return found[0];
}
function near(got, want, what) { assert(Math.abs(got - want) < 0.01, what + ': ' + got + ', wanted ' + want); }

// --- a pen that hovers, and touches -------------------------------------------
pointerReports('move', { x: 50, y: 60, time: 1000, pressure: 0, tiltX: 30, tiltY: -20, twist: 90 });
assert(take('pointerover').pointerType === 'pen', 'pointerover is the pen\'s');
var e = take('pointermove');
assert(e.pointerType === 'pen' && e.pointerId === 1 && e.isPrimary, 'the pen is the mouse\'s pointer');
assert(e.pressure === 0 && e.buttons === 0 && e.button === -1, 'it hovers');
near(e.tiltX, 30, 'tiltX');
near(e.tiltY, -20, 'tiltY');
near(e.twist, 90, 'twist');
assert(log.indexOf(e) < log.indexOf(take('mousemove')), 'pointermove comes before mousemove');

log = [];
pointerReports('down', { x: 50, y: 60, time: 1010, pressure: 0.25, tangentialPressure: -0.5 });
e = take('pointerdown');
assert(e.button === 0 && e.buttons === 1, 'contact is button 0');
near(e.pressure, 0.25, 'pressure');
near(e.tangentialPressure, -0.5, 'tangentialPressure');
assert(e.getCoalescedEvents().length === 0, 'only a move has reports behind it');
assert(e.getPredictedEvents().length === 0, 'and points ahead');
assert(log.indexOf(e) < log.indexOf(take('mousedown')), 'pointerdown comes before mousedown');

// --- several reports in one move ----------------------------------------------
log = [];
pointerReports('move', [
    { x: 60, y: 60, time: 1100, pressure: 0.3 },
    { x: 70, y: 65, time: 1108, pressure: 0.4, tiltX: 5 },
    { x: 80, y: 70, time: 1116, pressure: 0.5 },
]);
e = take('pointermove');
near(e.clientX, 80, 'the event is at the last report');
var all = e.getCoalescedEvents();
assert(all.length === 3, 'three reports, got ' + all.length);
near(all[0].clientX, 60, 'the first');
near(all[1].clientX, 70, 'the second');
near(all[1].clientY, 65, 'the second');
near(all[1].offsetX, 50, 'offsetX is the element\'s');
near(all[1].pressure, 0.4, 'its own pressure');
near(all[1].tiltX, 5, 'its own tilt');
near(all[2].clientX, e.clientX, 'the last is the event\'s own');
assert(all[0] instanceof PointerEvent && all[0].isTrusted && all[0].pointerType === 'pen', 'each a PointerEvent');
assert(all[0].getCoalescedEvents().length === 0, 'with none behind it');
assert(e.getCoalescedEvents()[1] === all[1], 'the same events when asked again');
assert(e.getCoalescedEvents() !== all, 'in an array of the caller\'s own');

// --- the way on ---------------------------------------------------------------
// 10 px right and 5 px down every 8 ms.
var ahead = e.getPredictedEvents();
assert(ahead.length === 2, 'two points within 16 ms, got ' + ahead.length);
near(ahead[0].clientX, 90, 'one report on');
near(ahead[0].clientY, 75, 'one report on');
near(ahead[1].clientX, 100, 'two reports on');
near(ahead[1].pressure, 0.5, 'pressed as the event is');
assert(ahead[0].type === 'pointermove' && ahead[0].isTrusted, 'pointermove events');

// A rest forgets it, and one report says nothing of a direction.
log = [];
pointerReports('move', { x: 90, y: 75, time: 2000, pressure: 0.5 });
e = take('pointermove');
assert(e.getPredictedEvents().length === 0, 'nothing to go on after a rest');
assert(e.getCoalescedEvents().length === 1 && e.getCoalescedEvents()[0] === e, 'one report is the event itself');

log = [];
pointerReports('up', { x: 90, y: 75, time: 2010, pressure: 0 });
e = take('pointerup');
assert(e.pressure === 0 && e.buttons === 0 && e.button === 0, 'lifted');

// --- the eraser and the barrel button -----------------------------------------
log = [];
pointerReports('down', { x: 90, y: 75, pressure: 0.6, eraser: true });
e = take('pointerdown');
assert(e.button === 5 && e.buttons === 32, 'the eraser is button 5: ' + e.button + ', ' + e.buttons);
log = [];
pointerReports('move', { x: 95, y: 75, pressure: 0.6, eraser: true });
assert(take('pointermove').buttons === 32, 'and stays it');
log = [];
pointerReports('up', { x: 95, y: 75, pressure: 0, eraser: true });
e = take('pointerup');
assert(e.button === 5 && e.buttons === 0, 'and is what lifts');

log = [];
pointerReports('down', { x: 90, y: 75, pressure: 0.6 }, { button: 2 });
e = take('pointerdown');
assert(e.pointerType === 'pen' && e.button === 2 && e.buttons === 2, 'the barrel button is button 2');
pointerReports('up', { x: 90, y: 75, pressure: 0 }, { button: 2 });

// Pressed on the way of a stroke, it is a pointermove, and the pen stays down.
pointerReports('down', { x: 90, y: 75, pressure: 0.6 });
log = [];
pointerReports('down', { x: 92, y: 75, pressure: 0.7 }, { button: 2 });
assert(log.map(function (x) { return x.type; }).join() === 'pointermove,mousedown', 'no second pointerdown');
e = take('pointermove');
assert(e.pointerType === 'pen' && e.button === 2 && e.buttons === 3, 'pressed: ' + e.button + ', ' + e.buttons);
near(e.pressure, 0.7, 'pressure');
assert(take('mousedown').button === 2, 'the mouse\'s right button');
log = [];
pointerReports('move', { x: 95, y: 75, pressure: 0.7 });
assert(take('pointermove').buttons === 3, 'held');
log = [];
pointerReports('up', { x: 95, y: 75, pressure: 0.7 }, { button: 2 });
assert(log.map(function (x) { return x.type; }).join() === 'pointermove,mouseup', 'no pointerup');
e = take('pointermove');
assert(e.button === 2 && e.buttons === 1, 'let go: ' + e.button + ', ' + e.buttons);
log = [];
pointerReports('up', { x: 95, y: 75, pressure: 0 });
e = take('pointerup');
assert(e.button === 0 && e.buttons === 0, 'the pen lifts');

// --- the mouse ----------------------------------------------------------------
log = [];
mouseMove(100, 80);
e = take('pointermove');
assert(e.pointerType === 'mouse' && e.tiltX === 0 && e.pressure === 0, 'the mouse takes over');
log = [];
pointerReports('move', [{ x: 110, y: 80 }, { x: 120, y: 80 }], { device: 'mouse' });
e = take('pointermove');
assert(e.pointerType === 'mouse' && e.getCoalescedEvents().length === 2, 'a fast mouse\'s reports');

// --- events a page makes ------------------------------------------------------
var made = new PointerEvent('pointermove', { coalescedEvents: all, predictedEvents: ahead });
assert(made.getCoalescedEvents().length === 3 && made.getCoalescedEvents()[0] === all[0], 'coalescedEvents');
assert(made.getPredictedEvents().length === 2, 'predictedEvents');
assert(new PointerEvent('pointermove').getCoalescedEvents().length === 0, 'none unless given');
