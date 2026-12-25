// The boxes of the elements in one long inline run: each its own, in order, the
// same by getClientRects(), a Range and offsetLeft, and asking for all of them
// costs by their number and not by its square.
document.body.style.cssText = 'margin:0;font:16px/20px sans-serif';
document.body.innerHTML = '<div id="run" style="width:600px"></div>';
const run = document.getElementById('run');
function fill(n) {
    run.innerHTML = Array.from({ length: n }, (_, i) => `<span>w${i % 100}</span>`).join(' ');
    run.offsetWidth;
    return [...run.children];
}

const spans = fill(400);
const box = run.getBoundingClientRect();
let last = null, lines = 1;
for (const span of spans) {
    const [r, ...more] = span.getClientRects();
    assert(r && more.length === 0, 'one box to a word');
    assert(r.width > 5 && r.left >= box.left - 0.01 && r.right <= box.right + 0.01, 'in the line: ' + JSON.stringify(r));
    if (last) {
        const next = r.top > last.top + 1;
        if (next) lines++;
        assert(next ? r.left < last.left : Math.abs(r.top - last.top) < 0.01 && r.left > last.right,
               'after the one before: ' + JSON.stringify([last, r]));
    }
    last = r;
    const range = document.createRange();
    range.selectNodeContents(span);
    const [q] = range.getClientRects(), b = span.getBoundingClientRect();
    assert(Math.abs(q.left - r.left) < 0.05 && Math.abs(q.width - r.width) < 0.05, `a Range over it: ${q.left} ${q.width}, not ${r.left} ${r.width}`);
    assert(b.left === r.left && b.width === r.width, 'its bounding box');
    assert(Math.abs(span.offsetLeft - r.left) <= 1, `offsetLeft: ${span.offsetLeft}, not ${r.left}`);
}
assert(lines > 5, 'over many lines: ' + lines);

const whole = document.createRange();
whole.selectNodeContents(run);
const rects = [...whole.getClientRects()];
for (const span of spans) {
    const r = span.getBoundingClientRect();
    assert(rects.some(q => Math.abs(q.left - r.left) < 0.05 && Math.abs(q.top - r.top) < 0.05 && Math.abs(q.width - r.width) < 0.05),
           'the box of each is among those of a Range over all');
}

function cost(n) {
    const all = fill(n);
    let best = Infinity;
    for (let i = 0; i < 3; i++) {
        const t = perf.now();
        for (const span of all) span.getClientRects();
        whole.selectNodeContents(run);
        whole.getClientRects();
        best = Math.min(best, perf.now() - t);
    }
    return best;
}
cost(500);
const few = cost(1000), many = cost(4000);
console.log(`1000: ${few.toFixed(1)} ms, 4000: ${many.toFixed(1)} ms`);
assert(many < few * 9 + 30, `four times the words cost about four times as much: ${few} ms, ${many} ms`);
console.log('PASS');
