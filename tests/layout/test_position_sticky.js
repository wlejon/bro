// position: sticky. Layout leaves the box in flow (its top is a threshold, not
// a shift); as its scroll container scrolls it is clamped inside the
// scrollport, inset by the threshold, until its containing block's end
// carries it off. Paint, getBoundingClientRect and hit testing agree. Against
// the viewport when no ancestor scrolls.

document.body.style.cssText = 'margin: 0; background: rgb(0, 0, 0)';
const sc = document.createElement('div');
sc.style.cssText = 'position: absolute; left: 0; top: 0; width: 200px; height: 200px; overflow: auto; background: rgb(0, 0, 255)';
sc.innerHTML = '<div style="height: 400px"><div style="height: 50px"></div>' +
    '<div id="h" style="position: sticky; top: 0; height: 20px; background: rgb(255, 0, 0)"></div></div>' +
    '<div style="height: 800px"></div>';
document.body.appendChild(sc);
const page = document.createElement('div');
page.id = 'ph';
page.style.cssText = 'position: sticky; top: 10px; margin: 100px 0 0 300px; width: 50px; height: 20px; background: rgb(0, 255, 0)';
document.body.appendChild(page);
const tall = document.createElement('div');
tall.style.height = '3000px';
document.body.appendChild(tall);
flush();

const header = document.getElementById('h');
const px = (x, y) => {
    const img = frameImage();
    const i = (y * img.width + x) * 4;
    return [img.data[i], img.data[i + 1], img.data[i + 2]];
};
const is = (p, c) => p[0] === c[0] && p[1] === c[1] && p[2] === c[2];

assert(header.getBoundingClientRect().top === 50, `in flow before any scroll (${header.getBoundingClientRect().top})`);
assert(is(px(100, 5), [0, 0, 255]), `the scroller's top shows the scroller (${px(100, 5)})`);

sc.scrollTop = 120;
flush();
assert(header.getBoundingClientRect().top === 0, `scrolled past, it sticks at top: 0 (${header.getBoundingClientRect().top})`);
assert(is(px(100, 5), [255, 0, 0]), `and paints there (${px(100, 5)})`);
assert(document.elementFromPoint(100, 5) === header, 'and is hit there');

sc.scrollTop = 390;
flush();
assert(header.getBoundingClientRect().top === -10, `its section's end carries it off (${header.getBoundingClientRect().top})`);

const pageHeader = document.getElementById('ph');
assert(pageHeader.getBoundingClientRect().top === 100, `against the viewport, in flow at first (${pageHeader.getBoundingClientRect().top})`);
window.scrollTo(0, 500);
flush();
assert(pageHeader.getBoundingClientRect().top === 10, `the page scrolled, it sticks at top: 10px (${pageHeader.getBoundingClientRect().top})`);
assert(is(px(320, 15), [0, 255, 0]), `and paints there (${px(320, 15)})`);

// A header cell is held by its table, not by its row; so is a whole thead.
for (const what of ['th', 'thead']) {
    const box = document.createElement('div');
    box.style.cssText = 'position: fixed; left: 0; top: 200px; width: 200px; height: 100px; overflow: auto; background: rgb(0, 0, 255)';
    box.innerHTML = `<style>#t ${what} { position: sticky; top: 0; background: rgb(255, 0, 0) }</style>` +
        '<table id="t" style="width: 100%; border-collapse: collapse"><thead><tr><th style="height: 20px"></th></tr></thead><tbody>' +
        '<tr><td style="height: 30px"></td></tr>'.repeat(10) + '</tbody></table><div style="height: 300px"></div>';
    document.body.appendChild(box);
    box.scrollTop = 150;
    flush();
    const top = box.querySelector(what).getBoundingClientRect().top;
    assert(top === 200, `${what}: at the top of the scroller (${top})`);
    assert(is(px(100, 205), [255, 0, 0]), `${what}: painted there (${px(100, 205)})`);
    box.scrollTop = 400;
    flush();
    assert(box.querySelector(what).getBoundingClientRect().top < 180, `${what}: gone with the table`);
    box.remove();
}
console.log('test_position_sticky: OK');
