// bro.pdf.print: a forced break that comes a few pixels after the end of a full
// page, in the margin of its last block, is where the next page begins, though
// the ground of the whole text goes on across the page end. Its text once stood
// lower by what was left, and the side it asked for was lost.
const style = document.createElement('style');
document.head.appendChild(style);
const root = document.getElementById('root');
root.innerHTML = '<div id="all"><div id="fill">Filling</div><h1>Chapter</h1><p>Its text</p></div>';

/** Where the chapter's words stand, with `left` px of the page free under the block before and 10 px of margin on that. */
function chapter(left, side = 'page') {
    style.textContent = `body { width: auto; height: auto; margin: 0; font: 16px/20px sans-serif; } h1, p { margin: 0; font-size: 16px; }
        @page { size: 400px 500px; margin: 50px; } #all { background: #fff; } #fill { height: ${400 - left}px; margin-bottom: 10px; } h1 { break-before: ${side}; }`;
    flush();
    const doc = bro.pdf.open(bro.pdf.print()), [hit] = doc.search('Chapter');
    return { page: hit.page, y: hit.boxes[0].y, pages: doc.pageCount };
}

const free = chapter(100);
assert(free.page === 2 && free.pages === 2, JSON.stringify(free));
for (const left of [12, 10, 9, 5, 1, 0]) {
    const at = chapter(left);
    assert(at.page === 2 && at.pages === 2 && Math.abs(at.y - free.y) < 0.1, `${left} px left: ${JSON.stringify(at)}, not ${JSON.stringify(free)}`);
}
for (const left of [100, 5]) {
    const at = chapter(left, 'right');
    assert(at.page === 3 && Math.abs(at.y - free.y) < 0.1, `on a right page, ${left} px left: ${JSON.stringify(at)}`);
}
