// Text of `font-size: 0` takes no room and paints nothing: an element's own, a
// pseudo-element's, a shadow or a line under it, and what a form control shows.
// A child with a size of its own is painted as ever.

document.body.style.margin = '0';
let y = 0;
function line(html) {
    const d = document.createElement('div');
    d.style.cssText = `position: absolute; left: 0; top: ${y}px; width: 300px; height: 28px; background: #fff; color: #000; font-family: sans-serif`;
    d.innerHTML = html;
    document.body.appendChild(d);
    y += 32;
    return d;
}
function inked(d, x0 = 0, x1 = 300) {
    const px = getPixels(x0, d.offsetTop, x1 - x0, 28);
    for (let i = 0; i < px.data.length; i += 4) if (px.data[i] < 128) return true;
    return false;
}

const sheet = document.createElement('style');
sheet.textContent = '.before::before { content: "before"; font-size: 0 } input, textarea, select { all: unset; display: block; width: 200px; height: 24px; color: #000 }';
document.head.appendChild(sheet);

const none = {
    text: '<div style="font-size: 0">nothing here</div>',
    inherited: '<div style="font-size: 0"><span>nothing here</span></div>',
    spaced: '<div style="font-size: 0; letter-spacing: 3px; width: 0">nothing</div>',
    shadow: '<div style="font-size: 0; text-shadow: 2px 2px 0 #000">nothing here</div>',
    before: '<div class="before"></div>',
    input: '<input style="font-size: 0" value="nothing here">',
    textarea: '<textarea style="font-size: 0">nothing here</textarea>',
};
const lines = Object.entries(none).map(([name, html]) => [name, line(html)]);
const shown = line('<div style="font-size: 20px">shown</div>'), child = line('<div style="font-size: 0">hidden<b style="font-size: 18px">shown</b>hidden</div>');
flush();

assert(inked(shown), 'text with a size is painted');
for (const [name, d] of lines) assert(!inked(d), `${name}: painted, with a font size of 0`);
const b = child.querySelector('b').getBoundingClientRect();
assert(b.left === 0 && b.width > 20, b.left + ' ' + b.width + ': the child begins at the edge: what stands before it takes no room');
assert(inked(child, 0, Math.ceil(b.right)) && !inked(child, Math.ceil(b.right) + 2, 300), 'the child alone is painted');

// No room in any kind of box, and an em of nothing.
for (const display of ['block', 'inline-block', 'flex', 'inline-flex', 'grid', 'table', 'flow-root']) {
    const d = line(`<div class="z" style="display: ${display}; font-size: 0; padding-left: 1em">hidden<b style="font-size: 18px">shown</b><i>hidden</i></div>`);
    flush();
    const z = d.querySelector('.z').getBoundingClientRect(), kid = d.querySelector('b').getBoundingClientRect(), gone = d.querySelector('i').getBoundingClientRect();
    assert(kid.left === 0 && gone.width * gone.height === 0, `${display}: child at ${kid.left}, hidden text ${gone.width} by ${gone.height}`);
    if (/inline|table/.test(display)) assert(Math.abs(z.width - kid.width) < 0.6, `${display}: ${z.width} wide around ${kid.width}`);
}
console.log('PASS font-size 0');
