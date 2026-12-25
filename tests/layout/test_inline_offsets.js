// position: relative moves what is on a line, inline boxes and inline-blocks,
// with what is in them and without moving what is beside them; and an
// inline-block whose lines are lower than its text keeps its baseline
// (htmlayout, layout/block_inline.cpp, block_inline_items.cpp).
document.body.innerHTML = '<div id=place style="position:absolute;left:10px;top:10px;width:400px;font:20px/40px Georgia"></div>';
const place = document.getElementById('place');
const boxes = (style, inner = '4') => {
    place.innerHTML = `a<span id=s style="font-size:12px;${style}">${inner}</span><b id=after>b</b>`;
    const at = (node) => {
        const r = document.createRange();
        r.selectNodeContents(node);
        const b = r.getBoundingClientRect();
        return { x: b.left, y: b.top };
    };
    const s = document.getElementById('s'), b = s.getBoundingClientRect();
    return { box: { x: b.left, y: b.top }, text: at(s), after: at(document.getElementById('after')) };
};
const moved = (a, b, dx, dy) => Math.abs(b.x - a.x - dx) < 0.01 && Math.abs(b.y - a.y - dy) < 0.01;

for (const [what, style, inner] of [['inline', ''], ['with a box in it', '', 'c<i>4</i>'], ['inline-block', 'display:inline-block;'],
    ['holding a block', '', '<div>4</div>']]) {
    for (const [offset, dx, dy] of [['top:-8px', 0, -8], ['bottom:3px;left:5px', 5, -3], ['right:4px', -4, 0], ['top:1em', 0, 12]]) {
        const still = boxes(style + 'position:relative', inner), off = boxes(style + 'position:relative;' + offset, inner);
        assert(moved(still.box, off.box, dx, dy) && moved(still.text, off.text, dx, dy),
            `${what}, ${offset}: ${JSON.stringify(still)} to ${JSON.stringify(off)}`);
        assert(moved(still.after, off.after, 0, 0), `${what}, ${offset}: what is beside it stays`);
    }
}
// Offsets add up, and only relative boxes have them.
const nested = (a, b) => boxes(a, `<i style="${b}">4</i>`).text;
assert(moved(nested('position:relative', 'position:relative'), nested('position:relative;top:-8px', 'position:relative;top:3px'), 0, -5), 'nested');
assert(moved(boxes('').text, boxes('top:-8px').text, 0, 0), 'a static box has no offset');

// The same text at the same height, whatever the line height of its own lines.
const plain = boxes('display:inline-block').text, flat = boxes('display:inline-block;line-height:0').text;
assert(moved(plain, flat, 0, 0), `line-height 0: ${JSON.stringify(plain)} and ${JSON.stringify(flat)}`);
console.log('inline offsets OK');
