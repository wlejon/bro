// CSS.highlights painted by ::highlight(name), the caret at a point, the eye
// dropper, and the classes of events.
const root = document.getElementById('root') || document.body;
root.innerHTML =
    '<style>' +
    '#t { position: absolute; left: 20px; top: 40px; font: 24px/32px sans-serif; color: rgb(0,0,0); background: rgb(255,255,255); }' +
    '::highlight(found) { background-color: rgb(255,0,0); }' +
    '::highlight(over) { background-color: rgb(0,0,255); }' +
    '::spelling-error { background-color: rgb(0,255,0); }' +
    '</style><p id="t" style="margin:0">alpha <b id="b">beta</b> gamma</p>';
flush();

const p = document.getElementById('t');
const first = p.firstChild, bold = document.getElementById('b').firstChild, last = p.lastChild;

function rangeOf(a, i, b, j) {
    const r = document.createRange();
    r.setStart(a, i);
    r.setEnd(b, j);
    return r;
}
// The colour behind the text of a range: just inside the top of its box.
function behind(range) {
    flush();
    const r = range.getBoundingClientRect();
    const c = getPixel(Math.round(r.left + r.width / 2), Math.round(r.top + 1));
    return [c.r, c.g, c.b].map((v) => (v > 127 ? 1 : 0)).join('');
}

const alpha = rangeOf(first, 0, first, 5), beta = rangeOf(bold, 0, bold, 4), gamma = rangeOf(last, 1, last, 6);
assert(behind(alpha) === '111', 'nothing highlighted yet: ' + behind(alpha));

const found = new Highlight(rangeOf(first, 0, bold, 4));
CSS.highlights.set('found', found);
assert(CSS.highlights.size === 1 && CSS.highlights.get('found') === found && found.size === 1, 'registered');
assert(behind(alpha) === '100' && behind(beta) === '100', 'across two elements: ' + behind(alpha) + ' ' + behind(beta));
assert(behind(gamma) === '111', 'past its end: ' + behind(gamma));

// Priority, then the order of registration, decides what is on top.
const over = new Highlight(new StaticRange({ startContainer: bold, startOffset: 0, endContainer: last, endOffset: 6 }));
CSS.highlights.set('over', over);
assert(behind(beta) === '001' && behind(gamma) === '001', 'the later one on top: ' + behind(beta));
found.priority = 1;
assert(behind(beta) === '100', 'the higher priority on top: ' + behind(beta));

// A live range is followed.
const live = [...found][0];
live.setEnd(first, 5);
assert(behind(beta) === '001' && behind(alpha) === '100', 'the range moved: ' + behind(beta));

CSS.highlights.delete('found');
assert(behind(alpha) === '111', 'unregistered: ' + behind(alpha));
CSS.highlights.clear();

const typo = new Highlight(gamma);
typo.type = 'spelling-error';
CSS.highlights.set('typo', typo);
assert(behind(gamma) === '010', 'a spelling error: ' + behind(gamma));
typo.clear();
assert(behind(gamma) === '111', 'emptied: ' + behind(gamma));
CSS.highlights.clear();

let threw = '';
try { new StaticRange({ startContainer: document.doctype || 1, startOffset: 0, endContainer: p, endOffset: 0 }); } catch (e) { threw = e.name; }
assert(threw === (document.doctype ? 'InvalidNodeTypeError' : 'TypeError'), 'a bad static range: ' + threw);

// ---- the caret at a point
const box = beta.getBoundingClientRect();
const caret = document.caretPositionFromPoint(box.left + 1, box.top + box.height / 2);
assert(caret instanceof CaretPosition && caret.offsetNode === bold && caret.offset === 0, 'the caret before beta');
assert(Math.abs(caret.getClientRect().left - box.left) < 2, 'its rectangle');
const end = document.caretRangeFromPoint(box.right - 1, box.top + box.height / 2);
assert(end.startContainer === bold && end.startOffset === 4 && end.collapsed, 'the range after beta: ' + end.startOffset);
assert(document.caretPositionFromPoint(-5, 0) === null, 'outside the viewport');

// ---- events are instances of their classes
const seen = {};
const note = (e) => { seen[e.type] = e.constructor.name; };
for (const t of ['click', 'keydown', 'scroll', 'mousedown']) p.addEventListener(t, note);
p.click();
p.dispatchEvent(new KeyboardEvent('keydown', { key: 'a' }));
assert(seen.click === 'PointerEvent' || seen.click === 'MouseEvent', 'click: ' + seen.click);
assert(seen.keydown === 'KeyboardEvent', 'keydown: ' + seen.keydown);

// ---- the eye dropper
p.style.background = 'rgb(18,52,86)';
flush();
let picked = null, refused = '';
new EyeDropper().open().then((c) => { picked = c.sRGBHex; });
new EyeDropper().open().catch((e) => { refused = e.name; });
const area = p.getBoundingClientRect();
delete seen.click;
p.dispatchEvent(new MouseEvent('click', { bubbles: true, cancelable: true, button: 0, clientX: area.left + 1, clientY: area.top + 1 }));
assert(waitUntil(() => picked !== null && refused !== ''), 'the pick settles');
assert(picked === '#123456', 'the colour under the pointer: ' + picked);
assert(refused === 'InvalidStateError', 'one pick at a time: ' + refused);
assert(seen.click === undefined, 'the choosing click reaches nothing');

console.log('test_custom_highlight: done');
