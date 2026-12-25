// ResizeObserver: which sizes it reports (the content box without the padding,
// the border box, device pixels, in the element's own px), when it stays
// silent, and that watching many boxes nothing happens to costs little.
const root = document.getElementById('root');
root.innerHTML = '<div id="a" style="box-sizing:content-box;width:100.5px;height:40px;padding:3px 5px;border:2px solid"></div><span id="s">text</span>' +
    '<canvas id="c" width="30" height="20" style="display:inline"></canvas><svg id="v" width="50" height="50"><rect id="r" width="20" height="10"/></svg>';
flush();
const $ = id => document.getElementById(id);

let seen = [];
const text = e => `${e.target.id} ${[e.contentRect, { width: e.borderBoxSize[0].inlineSize, height: e.borderBoxSize[0].blockSize },
    { width: e.devicePixelContentBoxSize[0].inlineSize, height: e.devicePixelContentBoxSize[0].blockSize }].map(r => `${r.width}x${r.height}`).join(' ')}`;
const watch = new ResizeObserver(entries => { for (const e of entries) seen.push(text(e)); });
const after = act => { seen = []; act(); flush(); return seen.join(', '); };
const is = (got, want, what) => assert(got === want, `${what}: ${JSON.stringify(got)}, not ${JSON.stringify(want)}`);
const device = (w, h) => `${Math.round(w * devicePixelRatio)}x${Math.round(h * devicePixelRatio)}`;

let origin;
const place = new ResizeObserver(([e]) => { origin = `${e.contentRect.left} ${e.contentRect.top}`; place.disconnect(); });
is(after(() => { watch.observe($('a')); place.observe($('a')); }), `a 100.5x40 114.5x50 ${device(100.5, 40)}`, 'the first report');
is(origin, '5 3', 'the content rect begins inside the padding');
is(after(() => {}), '', 'nothing changed');
is(after(() => { $('a').style.transform = 'scale(2)'; }), '', 'a transform is no size');
is(after(() => { $('a').style.padding = '10px'; }), '', 'nor is padding, of the content box');
is(after(() => { $('a').style.zoom = '2'; }), '', 'nor zoom');
is(after(() => { $('a').style.width = '60px'; }), `a 60x40 84x64 ${device(60, 40)}`, 'a width');
is(after(() => { $('a').style.display = 'none'; }), 'a 0x0 0x0 0x0', 'hidden');
is(after(() => { $('a').style.display = ''; }), `a 60x40 84x64 ${device(60, 40)}`, 'shown');
is(after(() => { root.style.display = 'none'; }), 'a 0x0 0x0 0x0', 'in what is hidden');
root.style.display = ''; flush();

// Again, for the border box: the padding counts then.
is(after(() => watch.observe($('a'), { box: 'border-box' })), `a 60x40 84x64 ${device(60, 40)}`, 'another box is another observation');
is(after(() => { $('a').style.padding = '0'; }), `a 60x40 64x44 ${device(60, 40)}`, 'padding, of the border box');
is(after(() => $('a').remove()), 'a 0x0 0x0 0x0', 'taken out');

is(after(() => watch.observe($('s'))), '', 'an inline box has no size');
is(after(() => watch.observe($('c'))), `c 30x20 30x20 ${device(30, 20)}`, 'a replaced one has');
is(after(() => watch.observe($('r'))), `r 20x10 20x10 ${device(20, 10)}`, 'a shape has its bounds');
is(after(() => $('r').setAttribute('width', '25')), `r 25x10 25x10 ${device(25, 10)}`, 'and tells of them');
watch.disconnect();

// Many that stay as they are. What it costs is compared with the same page
// unwatched, and against reading as many sizes by hand.
root.innerHTML = '<i style="display:block;height:1px"></i>'.repeat(3000); flush();
const boxes = [...root.children], times = f => { const t = perf.now(); for (let i = 0; i < 10; i++) f(); return perf.now() - t; };
const many = new ResizeObserver(() => {}); for (const b of boxes) many.observe(b); flush();
const frame = () => { advanceTime(16); }, watched = times(frame); many.disconnect(); frame();
const plain = times(frame), byHand = times(() => { for (const b of boxes) { b.getBoundingClientRect(); getComputedStyle(b).paddingLeft; } });
console.log(`10 frames: ${watched.toFixed(1)} ms watching 3000 boxes, ${plain.toFixed(1)} ms watching none; read by hand ${byHand.toFixed(1)} ms`);
assert(watched - plain < byHand / 2, 'watching costs less than measuring');
root.innerHTML = '';
