// A shrink-to-fit box whose inline content is followed by a block child: the
// inline pieces still share one line (an anonymous block), so the box's
// max-content width is that line's whole width, inline elements included,
// not the widest single piece.

const root = document.getElementById('root');
const cases = {
    // The reference: the same words as one text run.
    text: 'Hopper dash<span style="display:block">x</span>',
    span: 'Hopper <span>dash</span><span style="display:block">x</span>',
    nowrap: 'Hopper <span>dash</span><span style="display:block">x</span>',
    after: '<span style="display:block">x</span>Hopper <span>dash</span>',
};
root.innerHTML = Object.entries(cases).map(([k, h]) =>
    `<div><span id="${k}" style="display:inline-block;font-size:12px${k === 'nowrap' ? ';white-space:nowrap' : ''}">${h}</span></div>`).join('') +
    // A flex item (a button) with the same content.
    '<div style="display:flex"><button id="button" style="white-space:nowrap;font-size:12px;padding:0;border:0">' +
    'Hopper <span>dash</span><span style="display:block;font-size:10px">x</span></button></div>' +
    // Two runs around a block: the wider run sets the width.
    '<div><span id="runs" style="display:inline-block;font-size:12px">a <b>b</b><div>x</div>Hopper <i>dash</i> more</span></div>';
flush();

const w = (id) => document.getElementById(id).getBoundingClientRect().width;
const ref = w('text');
assert(ref > 50, 'the reference line is measured, got ' + ref);
for (const id of ['span', 'nowrap', 'after', 'button']) {
    assert(Math.abs(w(id) - ref) < 1.5, `${id}: an inline element before or after a block counts on its line, got ${w(id)} for ${ref}`);
    const el = document.getElementById(id);
    assert(el.scrollWidth <= Math.ceil(w(id)) + 1, `${id}: nothing overflows, scrollWidth ${el.scrollWidth} for ${w(id)}`);
}
assert(w('runs') > ref + 10, 'the widest run sets the width, got ' + w('runs'));

root.innerHTML = '';
