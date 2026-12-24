// Smooth scrolls, scroll snapping and scrollend (src/dom/scroll_motion.h), and tab-size.
document.body.innerHTML = `<style>body{margin:0} .s{width:200px;height:100px;overflow:auto} .p{height:100px}
#snap{scroll-snap-type:y mandatory} #snap .p{scroll-snap-align:start} #near{scroll-snap-type:y proximity} #near .p{scroll-snap-align:start}
#css{scroll-behavior:smooth} pre{font:16px monospace;margin:0;white-space:pre}</style>
<div id=a class=s><div style="height:2000px;width:900px"></div></div>
<div id=css class=s><div style="height:2000px"></div></div>
<div id=snap class=s>${'<div class=p>x</div>'.repeat(6)}</div>
<div id=near class=s>${'<div class=p>x</div>'.repeat(6)}</div>
<div id=out class=s><div style="height:300px"></div><div id=in class=s><div style="height:600px"></div><b id=deep style="display:block">deep</b></div><div style="height:900px"></div></div>
<pre id=t8>\tx</pre><pre id=t2 style="tab-size:2">\tx</pre><pre id=tp style="tab-size:30px">\tx</pre>
<div style="height:3000px"></div><p id=foot>foot</p>`;
flush();
const $ = (id) => document.getElementById(id);
const frames = (n) => { for (let i = 0; i < n; i++) advanceTime(16); };
const ends = {};
for (const id of ['a', 'css', 'snap', 'near', 'out', 'in']) { ends[id] = 0; $(id).addEventListener('scrollend', () => ends[id]++); }

// Over time, ever nearer, both axes on one line, and one end.
const a = $('a');
let events = 0;
a.addEventListener('scroll', () => events++);
a.scrollTo({ top: 1000, left: 500, behavior: 'smooth' });
assert(a.scrollTop === 0, 'it has not moved yet');
let last = 0, seen = 0;
for (let i = 0; i < 100 && ends.a === 0; i++) {
    advanceTime(16);
    assert(a.scrollTop >= last, 'never back: ' + a.scrollTop + ' after ' + last);
    assert(Math.abs(a.scrollTop - 2 * a.scrollLeft) < 0.01, 'both axes together: ' + a.scrollTop + ', ' + a.scrollLeft);
    if (a.scrollTop > last) seen++;
    last = a.scrollTop;
}
assert(a.scrollTop === 1000 && a.scrollLeft === 500 && seen > 10 && events > 10, `${a.scrollTop}, ${a.scrollLeft} in ${seen} steps`);
frames(20);
assert(ends.a === 1, 'one scrollend: ' + ends.a);

// A new aim is taken up at the speed it has; a scroll at once stands.
a.scrollTo({ top: 0, behavior: 'smooth' });
frames(12);
const before = a.scrollTop; advanceTime(16); const v0 = a.scrollTop - before;
a.scrollTo({ top: 100, behavior: 'smooth' });
const at = a.scrollTop; advanceTime(16); const v1 = a.scrollTop - at;
assert(v0 < -5 && Math.abs(v1 - v0) < Math.abs(v0) * 0.35, `no jolt: ${v0} then ${v1} a frame`);
a.scrollTop = 700;
frames(60);
assert(a.scrollTop === 700, 'a scroll at once ends the smooth one: ' + a.scrollTop);
const was = ends.a;
a.scrollTo({ top: 700, behavior: 'smooth' }); frames(5);
assert(ends.a === was, 'nowhere to go, no end');

// CSS scroll-behavior: script's scrolls, unless they say instant.
$('css').scrollTop = 400; advanceTime(16);
assert($('css').scrollTop > 0 && $('css').scrollTop < 400, 'scroll-behavior: ' + $('css').scrollTop);
frames(60);
assert($('css').scrollTop === 400 && ends.css === 1, 'there: ' + $('css').scrollTop);
$('css').scrollTo({ top: 10, behavior: 'instant' });
assert($('css').scrollTop === 10, 'instant');

// Snapping: script's scroll lands on a place at once; a wheel's is drawn on.
$('snap').scrollTop = 230; frames(3);
assert($('snap').scrollTop === 200 && ends.snap === 1, 'to the nearest: ' + $('snap').scrollTop + ', ends ' + ends.snap);
$('snap').scrollTo({ top: 390, behavior: 'smooth' }); frames(60);
assert($('snap').scrollTop === 400, 'a smooth one aims there: ' + $('snap').scrollTop);
$('near').scrollTop = 160; frames(3);
assert($('near').scrollTop === 160 || $('near').scrollTop === 200, 'proximity: ' + $('near').scrollTop);
$('near').scrollTop = 150; frames(3);
assert($('near').scrollTop === 150, 'not from so far: ' + $('near').scrollTop);

// Into view through two scrollers and the page, each smoothly.
$('deep').scrollIntoView({ behavior: 'smooth', block: 'nearest' });
assert($('in').scrollTop === 0 && $('out').scrollTop === 0, 'not at once');
frames(80);
const d = $('deep').getBoundingClientRect(), o = $('out').getBoundingClientRect();
assert($('in').scrollTop > 0 && $('out').scrollTop > 0 && d.top >= o.top - 1 && d.bottom <= o.bottom + 1, `seen: ${d.top}..${d.bottom} in ${o.top}..${o.bottom}`);

// The page.
let pageEnds = 0;
document.addEventListener('scrollend', () => pageEnds++);
document.documentElement.addEventListener('scrollend', () => pageEnds++);
window.scrollTo({ top: 1500, behavior: 'smooth' }); advanceTime(16);
assert(scrollY < 1500, 'the page moves too: ' + scrollY);
frames(80);
assert(scrollY === 1500 && pageEnds >= 1, 'there: ' + scrollY + ', ends ' + pageEnds);

const x = (id) => { const r = document.createRange(); r.setStart($(id).firstChild, 0); r.setEnd($(id).firstChild, 1); return r.getBoundingClientRect().width; };
assert(Math.abs(x('t8') - 4 * x('t2')) < 0.1 && Math.abs(x('tp') - 30) < 0.1, `tab-size: ${x('t8')}, ${x('t2')}, ${x('tp')}`);

// A turn of the wheel: on to the next place in its direction, however short.
window.scrollTo(0, 0);
$('snap').scrollTop = 0; frames(3);
const r = $('snap').getBoundingClientRect(), n0 = ends.snap;
wheel(r.left + 50, r.top + 50, 0.3);
frames(1);
const nudged = $('snap').scrollTop;
frames(60);
assert(nudged > 0 && nudged < 50 && $('snap').scrollTop === 100, `the wheel: ${nudged}, then ${$('snap').scrollTop}`);
assert(ends.snap === n0 + 1, 'and one end: ' + (ends.snap - n0));
