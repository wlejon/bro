// Text is divided between columns by its lines, whether it is a paragraph's or
// the container's own.
const $ = (s) => document.querySelector(s);
const line = 'Boats knock against the wall and the first gulls argue over nothing at all. ';
document.body.innerHTML = `<style>*{box-sizing:border-box} body{margin:0;background:#fff;font:16px/20px Arial} .c{width:620px;column-count:3;column-gap:10px;margin-bottom:20px} p{margin:0}</style>
<div class=c id=a><p id=p>${line.repeat(3)}<a id=l href="#">a link of some length that wraps across lines</a> ${line.repeat(2)}</p></div><div class=c id=b>${line.repeat(5)}</div><div class=c id=k><p style="break-inside:avoid">${line.repeat(4)}</p></div>`;
flush();
const inkIn = (r, i) => { const d = getPixels(r.x + i * 210, r.y, 200, r.height).data; let n = 0; for (let k = 0; k < d.length; k += 4) if (d[k] < 128) ++n; return n; };
for (const id of ['a', 'b']) {
    const r = $('#' + id).getBoundingClientRect(), ink = [0, 1, 2].map((i) => inkIn(r, i));
    assert(Math.min(...ink) > Math.max(...ink) * 0.4, `${id}: ink in each column ${ink}`);
    assert(r.height % 20 === 0 && r.height > 40 && r.height < 200, `${id} is as tall as a column: ${r.height}`);
}
const kept = $('#k').getBoundingClientRect(); assert(inkIn(kept, 0) > 100 && inkIn(kept, 1) + inkIn(kept, 2) === 0, 'what must not break does not');
const p = $('#p').getBoundingClientRect(); assert(p.width === 620 && p.height === $('#a').getBoundingClientRect().height, `the paragraph's box holds its columns: ${p.width} x ${p.height}`);

// Every character is where it is drawn: over all of them, lines go down a
// column and then on to the next.
const text = $('#p').firstChild, seen = new Set(); let last = [-1, -1];
for (let i = 0; i < text.length; i += 5) {
    const range = document.createRange(); range.setStart(text, i); range.setEnd(text, i + 1); const r = range.getBoundingClientRect(), at = [Math.floor(r.x / 210), r.y];
    assert(at[0] > last[0] || (at[0] === last[0] && at[1] >= last[1]), `character ${i} at column ${at}, after ${last}`); last = at; seen.add(at[0]);
}
assert(seen.size > 1, 'over ' + [...seen]);
const r = $('#l').getClientRects?.()[0] ?? $('#l').getBoundingClientRect(); assert(document.elementFromPoint(r.x + 4, r.y + 8)?.id === 'l', 'a link is where it shows: ' + document.elementFromPoint(r.x + 4, r.y + 8)?.id);

const before = $('#a').getBoundingClientRect().height; $('#a').style.width = '420px'; flush(); $('#a').style.width = '620px'; flush();
assert($('#a').getBoundingClientRect().height === before, 'and again after a change');
$('#b').style.color = '#111'; $('#p').style.color = '#111'; flush(); flush(); assert($('#p').getBoundingClientRect().width === 620 && $('#a').getBoundingClientRect().height === before, 'and laid out twice');
console.log('multicol text ok');
