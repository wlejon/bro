// text-wrap: balance, pretty and nowrap (htmlayout, layout/block_inline.cpp).
document.body.innerHTML = `<style>body{margin:0} p{margin:0;width:400px;font:20px/24px sans-serif;text-align:left}</style>
${['', 'text-wrap:balance', 'text-wrap:pretty', 'text-wrap:nowrap', 'text-wrap:balance;text-align:center'].map((s, i) => `<p id=p${i} style="${s}">The quick brown fox jumps over the lazy dog and runs away from <b>it</b> all.</p>`).join('')}
<p id=one style="text-wrap:balance">Short.</p>`;
flush();
const el = (i) => document.getElementById('p' + i);
// Each line's left edge and width, by the rectangles of its text.
const lines = (i) => {
    const r = document.createRange();
    r.selectNodeContents(el(i));
    const by = new Map();
    for (const q of r.getClientRects()) {
        const y = Math.round((q.top - el(i).getBoundingClientRect().top) / 24);
        const l = by.get(y) || { left: 1e9, right: 0 };
        by.set(y, { left: Math.min(l.left, q.left), right: Math.max(l.right, q.right) });
    }
    return [...by.values()].map((l) => ({ left: l.left, width: l.right - l.left }));
};
const plain = lines(0), even = lines(1), pretty = lines(2), centred = lines(4);
const spread = (l) => Math.max(...l.map((x) => x.width)) - Math.min(...l.map((x) => x.width));
const say = JSON.stringify({ plain, even, pretty });
assert(plain.length > 1 && even.length === plain.length, 'as many lines: ' + say);
assert(spread(even) < spread(plain) && spread(even) < 100, 'balanced: ' + say);
assert(pretty.length === plain.length && pretty.at(-1).width >= 99, 'no scrap at the end: ' + say);
assert(el(3).getBoundingClientRect().height === 24, 'nowrap');
assert(centred.every((l) => Math.abs(l.left + l.width / 2 - 200) < 4), 'centred in the box, not in the measure: ' + JSON.stringify(centred));
assert(document.getElementById('one').getBoundingClientRect().height === 24, 'one line stays one');
assert(getComputedStyle(el(1)).textWrapStyle === 'balance', 'its longhand');
console.log('text-wrap ok');
