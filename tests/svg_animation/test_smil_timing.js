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
