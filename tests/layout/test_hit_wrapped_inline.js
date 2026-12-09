// A wrapped inline's bounding box also covers the neighbours it shares its
// first and last line with. Pointing at a neighbour must find the neighbour,
// not the wrapped box drawn after it: with clickable sentences in a paragraph,
// a click on the first one used to land on the second.

const root = document.getElementById('root');
root.innerHTML =
    '<div id="p" style="position:absolute;left:100px;top:100px;width:400px;font:14px sans-serif;line-height:20px">' +
    '<span id="a">Yes, two things.</span>' +
    '<span id="b"> One row in the middle of the year is priced far above every other row of its kind, by a wide margin.</span>' +
    '<span id="c"> And one store has no rows at all for two weeks while the others go on trading.</span></div>';
flush();

let clicked = '';
for (const id of ['a', 'b', 'c']) document.getElementById(id).addEventListener('click', () => { clicked = id; });

for (const id of ['a', 'b', 'c']) {
    const rects = document.getElementById(id).getClientRects();
    assert(id === 'a' ? rects.length === 1 : rects.length > 1, `${id} is on ${rects.length} line(s)`);
    // Both ends and the middle of every line of it.
    for (const r of rects) {
        for (const x of [r.left + 2, r.left + r.width / 2, r.right - 2]) {
            const y = r.top + r.height / 2;
            const hit = document.elementFromPoint(x, y);
            assert(hit && hit.id === id, `${x.toFixed(0)},${y.toFixed(0)} is ${id}, got ${hit && hit.id}`);
            clicked = '';
            click(x, y);
            assert(clicked === id, `a click there reaches ${id}, got '${clicked}'`);
        }
    }
}

// Past the end of the last line is the paragraph.
const last = document.getElementById('c').getClientRects();
const end = last[last.length - 1];
assert(document.elementFromPoint(end.right + 10, end.top + 8).id === 'p', 'past the last line is the paragraph');

root.innerHTML = '';
