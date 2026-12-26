// A box whose content runs the other way (right to left, a reversed flex
// container, vertical-rl) scrolls down to minus what overflows its start.
// Chromium's numbers.
const box = (style, inner = '') => `<div style="box-sizing:content-box;${style}">${inner}</div>`;
const big = box('width:90px;height:80px;flex:none;margin:2px 3px 4px 6px');
const make = (style, inner = big) => {
    document.body.innerHTML = `<div style="box-sizing:content-box;width:50px;height:50px;padding:5px;overflow:auto;${style}">${inner}</div>`;
    return document.body.firstElementChild;
};
const range = (style, want, inner) => {
    const el = make(style, inner), got = [el.scrollWidth, el.scrollHeight];
    for (const to of [-1000, 1000]) {
        el.scrollLeft = to;
        el.scrollTop = to;
        got.push(el.scrollLeft, el.scrollTop);
    }
    assert(got.join() === want, `${style}: ${got.join()}, not ${want}`);
};
range('', '109,96,0,0,49,36');
range('direction:rtl', '109,96,-49,0,0,36');
range('display:flex;flex-direction:row-reverse', '109,96,-49,0,0,36');
range('direction:rtl;display:flex;flex-direction:row-reverse', '109,96,0,0,49,36');
range('display:flex;flex-direction:column-reverse', '109,96,0,-36,49,0');
range('display:flex;flex-direction:column-reverse', '109,182,0,-122,49,0', big + big);
range('display:flex;flex-wrap:wrap-reverse', '109,96,0,-36,49,0');
range('writing-mode:vertical-rl', '109,96,-49,0,0,36');
range('direction:rtl', '98,87,-38,0,0,27', box('width:20px;height:20px', big));
range('direction:rtl;position:relative', '60,60,0,0,0,0', box('position:absolute;left:80px;top:0;width:10px;height:10px'));

// Many children, laid out as one long flow.
range('direction:rtl', '109,4212,-49,0,0,1000', big.repeat(50));

// A log that grows at the bottom: it rests there, and what it holds is where it
// is drawn and hit.
const items = (n) => Array.from({ length: n }, (_, i) => box(`flex:none;height:20px;background:#0a${(i % 10)}`, i)).join('');
const log = make('display:flex;flex-direction:column-reverse;width:200px;height:100px;padding:0', items(20));
const top = (e) => e.getBoundingClientRect().top - log.getBoundingClientRect().top;
const under = (y) => {
    const r = log.getBoundingClientRect();
    return document.elementFromPoint(r.left + 10, r.top + y).textContent;
};
assert(log.scrollTop === 0 && top(log.firstElementChild) === 80 && under(90) === '0', 'it rests at the newest');
log.scrollBy(0, -40);
assert(log.scrollTop === -40 && top(log.firstElementChild) === 120 && under(90) === '2', `scrolled back: ${log.scrollTop}, ${under(90)}`);
log.lastElementChild.scrollIntoView();
assert(log.scrollTop === -300 && under(5) === '19', `to the oldest: ${log.scrollTop}`);
log.scrollTop = 0;

// The wheel and the bar, whose thumb rests at the bottom.
const r = log.getBoundingClientRect(), bar = r.right - 6;
wheel(r.left + 10, r.top + 10, -1);
assert(log.scrollTop < 0 && log.scrollTop > -300, `a notch up: ${log.scrollTop}`);
wheel(r.left + 10, r.top + 10, 100);
assert(log.scrollTop === 0, `down to where it rests: ${log.scrollTop}`);
mouseMove(bar, r.top + 90);
mouseDown(bar, r.top + 90);
mouseMove(bar, r.top - 200);
mouseUp(bar, r.top - 200);
assert(log.scrollTop === -300, `the thumb dragged to the top: ${log.scrollTop}`);
log.scrollTop = 0;

// scroll-snap, sticky and smooth scrolls go by the same range.
const row = make('direction:rtl;display:flex;width:100px;height:40px;padding:0;scroll-snap-type:x mandatory',
    ['a', 'b', 'c'].map((t) => box('flex:none;width:80px;height:20px;scroll-snap-align:start', t)).join(''));
row.scrollTo({ left: -85, behavior: 'smooth' });
assert(waitUntil(() => row.scrollLeft === -80), `snapped to the second: ${row.scrollLeft}`);
const held = make('display:flex;flex-direction:column-reverse;width:100px;height:100px;padding:0',
    items(10) + box('flex:none;height:20px;position:sticky;top:0', 'head'));
const head = held.lastElementChild;
const headTop = () => head.getBoundingClientRect().top - held.getBoundingClientRect().top;
assert(headTop() === 0, `a sticky head at rest: ${headTop()}`);
held.scrollTop = -60;
assert(headTop() === 0, `and scrolled back: ${headTop()}`);
console.log('scroll back ok');
