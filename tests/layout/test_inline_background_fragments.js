// A `display: inline` element that wraps paints a box per line it sits on, not
// one box around all of them.
//
// The background used to be drawn over the element's layout box, which for a
// wrapped inline is the union of its lines: a badge that started at the end of
// one line and finished at the start of the next covered both lines whole,
// burying the text before it on the first line and after it on the second.
// Each fragment is checked to carry the background, and the parts of each line
// outside the element are checked not to.

document.body.style.cssText = 'margin:0;background:#000;font:16px monospace;color:#000;';
document.body.innerHTML =
    '<div style="position:absolute;left:20px;top:20px;width:200px;">' +
    'aaaaaaaaaaaaaa <span id="s" style="background:#ff0000;">bb cc dd ee</span> ' +
    'ffff</div>';
flush();

const rects = [...document.getElementById('s').getClientRects()];
assert(rects.length === 2, 'the span wraps onto two lines, got ' + rects.length);
const [a, b] = rects;
assert(b.top > a.top, 'the second fragment is below the first');

function red(x, y) {
    const p = getPixel(Math.round(x), Math.round(y));
    return p.r > 200 && p.g < 60 && p.b < 60;
}

// Inside each fragment: background.
assert(red(a.left + a.width / 2, a.top + a.height / 2), 'first fragment is painted');
assert(red(b.left + b.width / 2, b.top + b.height / 2), 'second fragment is painted');

// First line, left of where the span starts: the text before it, no background.
assert(!red(25, a.top + a.height / 2),
       'the first line before the span is not covered by its background');
// Second line, right of where the span ends: no background.
assert(!red(b.right + 30, b.top + b.height / 2),
       'the second line after the span is not covered by its background');
