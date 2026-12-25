// When SVG's animations begin, repeat and end: offsets, events, other
// animations' times, script, restart; and the events they fire.

const near = (a, b, by, what) => assert(Math.abs(a - b) <= by, `${what}: ${a}, not ${b} to within ${by}`);
const eq = (got, want, what) => assert(got === want, `${what}: ${got}, not ${want}`);
const throws = (name, fn, what) => {
    let e = null;
    try { fn(); } catch (x) { e = x; }
    assert(e !== null && e.name === name, `${what}: ${e === null ? 'nothing thrown' : e.name}, not ${name}`);
};

document.body.innerHTML = `<svg id="s" width="200" height="200">
  <rect id="r" width="10" height="10">
    <animate id="a" attributeName="x" from="0" to="100" begin="1s" dur="2s" repeatCount="2"/>
    <animate id="b" attributeName="y" from="0" to="100" begin="a.end+1s" dur="1s"/>
    <animate id="c" attributeName="width" from="10" to="20" begin="a.repeat(1)" dur="1s"/>
    <animate id="d" attributeName="height" from="10" to="20" begin="r.click+0.5s" dur="1s"/>
    <animate id="e" attributeName="rx" from="0" to="5" begin="indefinite" dur="4s" end="indefinite"/>
    <animate id="f" attributeName="ry" from="0" to="5" begin="0s; 1s" dur="3s" restart="never"/>
  </rect>
</svg>`;
const $ = (id) => document.getElementById(id);
const log = [];
for (const id of ['a', 'b', 'c', 'd', 'e']) {
    for (const type of ['beginEvent', 'repeatEvent', 'endEvent']) $(id).addEventListener(type, () => log.push(id + ' ' + type));
}
flush();
const svg = $('s');

assert($('a').targetElement === $('r'), 'targetElement');
eq($('a').getSimpleDuration(), 2, 'getSimpleDuration');
throws('InvalidStateError', () => $('e').getStartTime(), 'getStartTime before a begin');

// The clock runs with the page's.
const from = svg.getCurrentTime();
advanceTime(500);
flush();
near(svg.getCurrentTime() - from, 0.5, 0.02, 'half a second on');

const run = (to) => {
    while (svg.getCurrentTime() < to) {
        advanceTime(50);
        flush();
    }
};
run(2);
near($('a').getStartTime(), 1, 0.001, 'an offset');
near($('r').x.animVal.value, (svg.getCurrentTime() - 1) * 50, 0.5, 'part of the way');
near($('f').getStartTime(), 0, 0.001, 'one that never restarts');
run(3.5);
near($('c').getStartTime(), 3, 0.001, "another's repeat");
run(6.5);
near($('b').getStartTime(), 6, 0.001, "another's end and an offset");
assert(waitUntil(() => log.includes('a endEvent') && log.includes('b beginEvent')), log.join(', '));
eq(log.filter((l) => l.startsWith('a ')).join(', '), 'a beginEvent, a repeatEvent, a endEvent', 'the events of one');

// An event and an offset.
assert(!log.includes('d beginEvent'), 'not without its event');
const clicked = svg.getCurrentTime();
$('r').dispatchEvent(new MouseEvent('click', { bubbles: true }));
run(clicked + 1);
near($('d').getStartTime(), clicked + 0.5, 0.06, 'an event and an offset');

// Script
const begun = svg.getCurrentTime();
$('e').beginElement();
near($('e').getStartTime(), begun, 0.06, 'beginElement');
run(begun + 1);
near($('r').rx.animVal.value, (svg.getCurrentTime() - $('e').getStartTime()) * 1.25, 0.1, 'as it goes');
$('e').endElement();
run(begun + 1.2);
near($('r').rx.animVal.value, 0, 0.001, 'endElement');

// The clock set: events for having begun or ended by it, not for what it passed
// over. A clock of its own, stopped.
const own = document.createElement('div');
document.body.append(own);
const stopped = (markup) => {
    own.innerHTML = `<svg width="100" height="100">${markup}</svg>`;
    flush();
    const el = own.firstChild;
    el.pauseAnimations();
    const heard = [];
    for (const a of el.querySelectorAll('animate, set, animateTransform, animateMotion')) {
        for (const type of ['beginEvent', 'repeatEvent', 'endEvent']) a.addEventListener(type, () => heard.push(type));
    }
    let last = 0;
    return (to) => {
        el.setCurrentTime(to);
        advanceTime(20);
        flush();
        const since = heard.slice(last).join(' ');
        last = heard.length;
        return since;
    };
};
let seek = stopped('<rect width="9" height="9"><set attributeName="x" to="5" begin="2s; 6s" dur="1s" repeatCount="2" fill="freeze"/></rect>');
eq(seek(2.5), 'beginEvent', 'set into an interval');
eq(seek(3.5), '', 'to its next repeat');
eq(seek(7.5), 'endEvent beginEvent', 'into another interval');
eq(seek(2.5), 'endEvent beginEvent', 'and back');
eq(seek(5), 'endEvent', 'between the two');
eq(seek(1), '', 'before both');
eq(seek(20), '', 'past both');

// Timing written while it runs.
seek = stopped('<rect width="9" height="9"><set attributeName="x" to="5"/></rect>');
seek(1);
own.querySelector('set').setAttribute('end', '0s');
eq(seek(1), 'endEvent', 'an end put before the clock');
eq(own.querySelector('rect').x.animVal.value, 0, 'and its value is gone');

// Clock values: minutes and seconds in two digits, under 60.
for (const [dur, want] of [['00:30:01', 1801], ['00:01.50', 1.5], ['101:00:01', 363601], ['250ms', 0.25], ['1.5min', 90],
    ['99:01', null], ['00:59:9.9', null], ['5:30', null], ['00:59:59.', null], ['01::01', null]]) {
    stopped(`<rect width="9" height="9"><animate attributeName="x" from="0" to="9" dur="${dur}"/></rect>`);
    const a = own.querySelector('animate');
    if (want === null) throws('NotSupportedError', () => a.getSimpleDuration(), `dur="${dur}"`);
    else near(a.getSimpleDuration(), want, 0.001, `dur="${dur}"`);
}

// Values it cannot read leave an animation without effect.
for (const parts of ['from="100   px" to="200px"', 'to="A"', 'by="5 junk"', 'values="0;5;x;7"']) {
    seek = stopped(`<rect width="9" height="9"><animate attributeName="width" dur="4s" ${parts}/></rect>`);
    seek(3);
    eq(own.querySelector('rect').width.animVal.value, 9, parts);
}
seek = stopped('<rect width="9" height="9" transform="scale(2 1)"><animateTransform attributeName="transform" type="scale" dur="4s" from="2 2 a" to="3 3"/></rect>');
seek(2);
eq(own.querySelector('rect').getCTM().a, 2, 'a transform it cannot read');
seek = stopped('<rect width="9" height="9"><animateMotion from="0,0" to="200,0" rotate="45deg" dur="4s"/></rect>');
seek(2);
near(own.querySelector('rect').getCTM().e, 100, 0.01, 'motion');
near(own.querySelector('rect').getCTM().b, 0, 1e-6, 'rotate is a plain number');

// An animated class is what rules match, and not what the DOM has.
own.innerHTML = '<style>.warm { fill: rgb(255, 0, 0) } .warm > rect { stroke: rgb(0, 0, 255) }</style>'
    + '<svg width="99" height="99"><g id="k"><set attributeName="class" to="warm" begin="1s" dur="1s"/><rect width="9" height="9"/></g></svg>';
flush();
const inner = own.querySelector('rect');
const clock = own.querySelector('svg');
clock.pauseAnimations();
for (const [t, fill, stroke] of [[1.5, 'rgb(255, 0, 0)', 'rgb(0, 0, 255)'], [2.5, 'rgb(0, 0, 0)', 'none']]) {
    clock.setCurrentTime(t);
    flush();
    eq(getComputedStyle(inner).fill, fill, `fill at ${t}`);
    eq(getComputedStyle(inner).stroke, stroke, `stroke at ${t}`);
    assert(!$('k').hasAttribute('class') && own.querySelector('.warm') === null, 'the attribute is as it was');
}

// Handlers are of beginEvent, not of an event named begin.
own.innerHTML = '<svg><set id="h" attributeName="x" begin="indefinite"/></svg>';
let calls = 0;
$('h').onbegin = () => calls++;
$('h').dispatchEvent(new Event('begin'));
eq(calls, 0, "an event named 'begin'");
$('h').dispatchEvent(new Event('beginEvent'));
eq(calls, 1, "one named 'beginEvent'");
own.remove();

// Paused, the page's time goes by without it.
svg.pauseAnimations();
const still = svg.getCurrentTime();
advanceTime(1000);
flush();
near(svg.getCurrentTime(), still, 1e-6, 'pauseAnimations');
svg.unpauseAnimations();
advanceTime(100);
flush();
near(svg.getCurrentTime(), still + 0.1, 0.02, 'unpauseAnimations');
