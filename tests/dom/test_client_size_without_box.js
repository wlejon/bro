// What is not shown has no size and no rects, whatever its `width` attribute
// says (CSSOM View); a canvas fitted to its own size from a ResizeObserver
// must not grow by itself while it is hidden.

const holder = document.createElement('div');
document.body.appendChild(holder);

function sized(tag) {
    const e = document.createElement(tag);
    e.setAttribute('width', '64');
    e.setAttribute('height', '32');
    return e;
}
function none(e, what) {
    const r = e.getBoundingClientRect();
    const got = [e.clientWidth, e.clientHeight, e.offsetWidth, e.offsetHeight, r.width, r.height, e.getClientRects().length].join(' ');
    assert(got === '0 0 0 0 0 0 0', what + ': ' + got);
}

for (const tag of ['canvas', 'img', 'video', 'iframe']) {
    const e = sized(tag);
    none(e, tag + ' in no document');
    holder.appendChild(e);
    assert(e.clientWidth === 64 && e.clientHeight === 32 && e.getClientRects().length === 1,
        tag + ' shown: ' + e.clientWidth + ' ' + e.clientHeight);
    e.style.display = 'none';
    none(e, tag + ' hidden');
    e.style.display = '';
    holder.style.display = 'none';
    none(e, tag + ' in what is hidden');
    holder.style.display = '';
    assert(e.clientWidth === 64, tag + ' shown again');
    e.remove();
}

// A canvas is measured as any other element: padding counts, border does
// not, a box of no height has none, and the numbers are whole.
const c = sized('canvas');
holder.appendChild(c);
c.style.cssText = 'padding: 5px; border: 2px solid';
assert(c.clientWidth === 74 && c.clientHeight === 42, 'padding: ' + c.clientWidth + ' ' + c.clientHeight);
c.style.cssText = 'width: 33.8px; height: 0';
assert(c.clientWidth === 33 && c.clientHeight === 0, 'flat: ' + c.clientWidth + ' ' + c.clientHeight);
c.style.cssText = 'zoom: 2';
assert(c.clientWidth === 64 && c.clientHeight === 32, 'zoomed: ' + c.clientWidth + ' ' + c.clientHeight);

// Hidden, and fitted at twice its size whenever that is said to change.
c.style.cssText = 'display: none';
let calls = 0;
const watch = new ResizeObserver(() => {
    calls++;
    c.width = (c.clientWidth || c.width) * 2;
});
watch.observe(c);
for (let i = 0; i < 10; i++) advanceTime(16);
assert(calls <= 1 && c.width <= 128, 'it stays as it is: ' + calls + ' calls, ' + c.width + ' wide');
watch.disconnect();
holder.remove();
console.log('client size without a box: ok');
