// document.startViewTransition: the morph and the cross-fade over a scrolled
// page, its pseudo-elements in the cascade and to script, and its ends.
const root = document.documentElement;
document.body.innerHTML =
    '<style>' +
    'body { margin: 0; height: 3000px; background: rgb(255,255,255); }' +
    '#clip { position: absolute; left: 0; top: 500px; width: 200px; height: 50px; overflow: hidden; }' +
    '#card { position: absolute; left: 10px; top: 10px; width: 40px; height: 40px; background: rgb(255,0,0); view-transition-name: card; view-transition-class: tile; }' +
    '#card.on { left: 110px; width: 80px; height: 80px; background: rgb(0,0,255); }' +
    '::view-transition-group(*) { animation-duration: 1s; animation-timing-function: linear; }' +
    '::view-transition-group(.tile) { z-index: 7; }' +
    ':root:active-view-transition-type(forwards)::view-transition-image-pair(card) { z-index: 3; }' +
    '</style><div id="clip"><div id="card"></div></div>';
window.scrollTo(0, 500);
flush();

const card = document.getElementById('card');
const rgb = (x, y) => { const p = getPixel(x, y); return [p.r, p.g, p.b]; };
const near = (a, b) => a.every((v, i) => Math.abs(v - b[i]) <= 6);
const pseudo = (name) => getComputedStyle(root, '::view-transition-' + name);
const rejection = (p) => { const r = { name: '' }; p.then(() => { r.name = 'resolved'; }, (e) => { r.name = e.name; }); return r; };
assert(near(rgb(30, 30), [255, 0, 0]), 'the page before: ' + rgb(30, 30));
assert(!root.matches(':active-view-transition') && document.activeViewTransition === null, 'none is on');

let ready = false, updated = false, finished = false;
const t = document.startViewTransition({ update() { card.className = 'on'; }, types: ['forwards'] });
t.ready.then(() => { ready = true; });
t.updateCallbackDone.then(() => { updated = true; });
t.finished.then(() => { finished = true; });
assert(t instanceof ViewTransition && document.activeViewTransition === t, 'a ViewTransition');
assert(card.className === '', 'the callback is not called at once');
assert(root.matches(':active-view-transition') && root.matches(':active-view-transition-type(forwards, x)'), 'it is on, of its type');
assert(waitUntil(() => ready), 'ready');
assert(updated && !finished && card.className === 'on', 'the callback was called');

// Halfway, held there.
const all = document.getAnimations();
const names = all.map((a) => a.effect.pseudoElement).sort().join(' ');
assert(names === '::view-transition-group(card) ::view-transition-group(root) ::view-transition-new(card) ' +
    '::view-transition-new(root) ::view-transition-old(card) ::view-transition-old(root)', names);
for (const a of all) { a.pause(); a.currentTime = 500; }
flush();
assert(Math.abs(parseFloat(pseudo('group(card)').width) - 60) < 0.1, 'the group between the two sizes: ' + pseudo('group(card)').width);
assert(pseudo('group(card)').zIndex === '7' && pseudo('group(root)').zIndex === 'auto', 'styled by class');
assert(pseudo('image-pair(card)').zIndex === '3', 'styled by the type of the transition');
assert(near(rgb(90, 30), [128, 0, 128]), 'both pictures, half each: ' + rgb(90, 30));
assert(near(rgb(90, 60), [128, 0, 128]), 'out of the clip its element is in: ' + rgb(90, 60));
assert(near(rgb(30, 30), [255, 255, 255]) && near(rgb(170, 30), [255, 255, 255]), 'at neither end: ' + rgb(30, 30) + ' / ' + rgb(170, 30));

// The new picture is live, and script animates its box.
card.style.background = 'rgb(0,255,0)';
flush();
assert(near(rgb(90, 30), [128, 128, 0]), 'the element as it is now: ' + rgb(90, 30));
const own = root.animate({ opacity: [0, 0] }, { duration: 1000, pseudoElement: '::view-transition-new(card)' });
own.pause();
flush();
assert(near(rgb(90, 30), [255, 128, 128]), 'only the old one: ' + rgb(90, 30));
own.cancel();
t.types.delete('forwards');
assert(!root.matches(':active-view-transition-type(forwards)'), 'its types are live');

for (const a of all) a.finish();
assert(waitUntil(() => finished), 'finished');
assert(document.activeViewTransition === null && !root.matches(':active-view-transition'), 'and gone');
assert(document.getAnimations().length === 0, 'its animations too');
assert(near(rgb(150, 30), [0, 255, 0]) && near(rgb(150, 60), [255, 255, 255]), 'the page again: ' + rgb(150, 30) + ' / ' + rgb(150, 60));

// Skipped before its callback, which is called all the same.
let called = 0;
const s = document.startViewTransition(() => { called++; });
const sReady = rejection(s.ready), sDone = rejection(s.finished);
s.skipTransition();
assert(waitUntil(() => sDone.name !== ''), 'a skipped one finishes');
assert(called === 1 && sReady.name === 'AbortError' && sDone.name === 'resolved', called + ' ' + sReady.name + ' ' + sDone.name);

// One takes the place of another; a callback that throws; two of one name.
const first = document.startViewTransition(), firstReady = rejection(first.ready);
const second = document.startViewTransition(() => { throw new RangeError('no'); });
const ends = [rejection(second.updateCallbackDone), rejection(second.ready), rejection(second.finished)];
assert(waitUntil(() => firstReady.name !== '' && ends.every((e) => e.name !== '')), 'both end');
assert(firstReady.name === 'AbortError' && ends.every((e) => e.name === 'RangeError'), firstReady.name + ' ' + ends.map((e) => e.name));

const twin = card.cloneNode();
card.parentNode.appendChild(twin);
const clash = document.startViewTransition(() => { called++; }), clashReady = rejection(clash.ready), clashDone = rejection(clash.finished);
assert(waitUntil(() => clashDone.name !== ''), 'it ends');
assert(clashReady.name === 'InvalidStateError' && called === 2, 'two of one name: ' + clashReady.name);
twin.remove();

// Its element goes while it runs.
const gone = document.startViewTransition(), goneReady = rejection(gone.ready), goneDone = rejection(gone.finished);
assert(waitUntil(() => goneReady.name === 'resolved'), 'it runs');
card.remove();
assert(waitUntil(() => goneDone.name === 'resolved') && document.activeViewTransition === null, 'and ends');

// waitUntil keeps it past its animations, a rejected promise as a settled one.
let release, refuse;
const kept = document.startViewTransition(), keptDone = rejection(kept.finished);
kept.waitUntil(new Promise((r) => { release = r; }));
kept.waitUntil(new Promise((_, r) => { refuse = r; }));
advanceTime(3000);
flush();
assert(keptDone.name === '' && document.activeViewTransition === kept, 'it waits');
release();
advanceTime(100);
flush();
assert(keptDone.name === '', 'for both');
refuse(new Error('no'));
assert(waitUntil(() => keptDone.name === 'resolved') && document.activeViewTransition === null, 'and then ends');

// A group in another's (view-transition-group): placed by it, moved and
// clipped with it.
const box = document.createElement('div');
box.id = 'box';
box.innerHTML = '<div id="dot"></div>';
const nesting = document.createElement('style');
nesting.textContent = '#box { position: absolute; left: 0; top: 520px; width: 100px; height: 40px; view-transition-name: box; view-transition-group: contain; }' +
    '#box.on { left: 200px; }' +
    '#dot { position: absolute; left: 80px; top: 10px; width: 40px; height: 20px; background: rgb(255,0,0); view-transition-name: dot; }' +
    '::view-transition-group-children(box) { overflow: clip; }';
document.head.appendChild(nesting);
document.body.appendChild(box);
flush();
const nested = document.startViewTransition(() => { box.className = 'on'; }), nestedReady = rejection(nested.ready);
assert(waitUntil(() => nestedReady.name === 'resolved'), 'a nested one runs');
for (const a of document.getAnimations()) { a.pause(); a.currentTime = 500; }
flush();
const places = (name) => (pseudo(name).transform.match(/-?[\d.]+/g) || []).slice(-2).map(Number);
assert(near(places('group(box)'), [100, 20]) && near(places('group(dot)'), [80, 10]),
       'one moves, the other stays in it: ' + places('group(box)') + ' / ' + places('group(dot)'));
assert(near(rgb(190, 40), [255, 0, 0]), 'painted where the outer one is: ' + rgb(190, 40));
assert(near(rgb(210, 40), [255, 255, 255]), 'and clipped by it: ' + rgb(210, 40));
nested.skipTransition();
box.remove();
nesting.remove();
flush();

let threw = '';
try { document.startViewTransition(5); } catch (e) { threw = e.name; }
assert(threw === 'TypeError', threw);
