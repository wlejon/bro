// A closed <select> too narrow for its selected option cuts the label with an
// ellipsis before the dropdown arrow, as Chromium draws it.
//
// The label used to be clipped only to the select's box, so a long value ran on
// under the arrow and the two read as one smudge. The strip just left of the
// arrow must be empty, and the label must still be drawn at the start.

document.body.style.cssText = 'margin:0;background:#000;';
document.body.innerHTML =
    '<select id="s" style="position:absolute;left:20px;top:20px;width:90px;height:24px;' +
    'padding:0;border:0;background:#000;color:#fff;font:16px monospace;">' +
    '<option>WWWWWWWWWWWWWWWWWWWWWWWW</option></select>';
flush();

const r = document.getElementById('s').getBoundingClientRect();

function lit(x0, x1) {
    for (let x = Math.round(x0); x <= Math.round(x1); x++)
        for (let y = Math.round(r.top + 4); y <= Math.round(r.bottom - 4); y++) {
            const p = getPixel(x, y);
            if (p.r > 100 || p.g > 100 || p.b > 100) return true;
        }
    return false;
}

assert(lit(r.left, r.left + 20), 'the label is drawn at the start of the select');
// The arrow occupies [right - 16, right - 8]; the 3px before it is the gap a
// cut label leaves.
assert(!lit(r.right - 19, r.right - 17),
       'nothing is drawn in the gap before the arrow: the label stops short of it');
