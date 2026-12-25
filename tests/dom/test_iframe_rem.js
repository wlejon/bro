// rem and vw inside a frame are of the frame's own root and viewport, whatever document was styled, laid out or drawn last.
document.documentElement.style.fontSize = '12px';
const frame = document.createElement('iframe');
frame.style.cssText = 'position:absolute;left:0;top:0;width:300px;height:200px;border:0';
frame.srcdoc = '<style>body{margin:0}#a{height:40px;padding-top:.75rem;margin-left:0;width:200px;border-top-left-radius:10vw;' +
    'background:linear-gradient(90deg,#ff0000 4rem,#0000ff 0)}</style><div id="a"></div>';
document.body.append(frame);
assert(waitUntil(() => frame.contentDocument && frame.contentDocument.querySelector('#a')), 'the frame is there');
const a = frame.contentDocument.querySelector('#a'), style = () => frame.contentWindow.getComputedStyle(a);
for (let turn = 0; turn < 3; turn++) {
    // The page round it is styled anew and drawn, and leaves its own sizes behind.
    document.body.style.color = `rgb(${turn}, 0, 0)`;
    flush(); advanceTime(50);
    assert(style().paddingTop === '12px', `turn ${turn}: ${style().paddingTop} is .75rem of 16px`);
    assert(a.getBoundingClientRect().height === 52, `turn ${turn}: ${a.getBoundingClientRect().height} high`);
}
// The gradient's stop at 4rem is 64 px, and would be 48 with the outer page's root.
const at = (x) => { const p = getPixel(x, 30); return Array.isArray(p) ? p : [p.r, p.g, p.b]; };
assert(at(56)[0] > 200 && at(56)[2] < 60, `red at 56 px: ${at(56)}`);
assert(at(72)[2] > 200 && at(72)[0] < 60, `blue at 72 px: ${at(72)}`);
console.log('PASS');
