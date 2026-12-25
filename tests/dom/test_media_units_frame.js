// Lengths in media queries have units, a frame's queries are of the frame
// whoever asks, and a frame is loaded when layout is read right after it is
// put in.
function frameOf(width, html) {
    const f = document.createElement('iframe');
    f.style.cssText = `width:${width}px;height:200px;border:0`;
    f.addEventListener('load', () => { f.loaded = true; });
    f.srcdoc = html;
    document.body.append(f);
    return f;
}
const page = '<!DOCTYPE html><style>p { color: rgb(255, 0, 0); } @media (min-width: 48rem) { p { color: rgb(0, 0, 255); } }</style><p>text</p>';
const wide = frameOf(768, page), narrow = frameOf(360, page);
document.body.getBoundingClientRect();   // the read that lays them out first
assert(waitUntil(() => wide.loaded && narrow.loaded), 'both frames load');

for (const [f, is] of [[wide, true], [narrow, false]]) {
    const win = f.contentWindow, name = f === wide ? 'wide' : 'narrow';
    assert(win.getComputedStyle(f.contentDocument.querySelector('p')).color === (is ? 'rgb(0, 0, 255)' : 'rgb(255, 0, 0)'), `${name}: @media in rem`);
    for (const q of ['(min-width: 768px)', '(min-width: 48rem)', '(min-width: 48em)', '(width >= 8in)', '(min-width: 576pt)'])
        assert(win.matchMedia(q).matches === is, `${name}: ${q}`);
    assert(win.matchMedia('(max-width: 47.99rem)').matches === !is, `${name}: under 48rem`);
}
const p = narrow.contentDocument.querySelector('p');
const inside = narrow.contentDocument.createRange();
inside.selectNodeContents(p);
assert(inside.getClientRects().length === 1 && inside.getBoundingClientRect().width > 5, 'a range in a frame has its rectangles');
