// A caret and a selection are painted with the text they are at.
//
// Regression: they were painted after the whole page, so a caret stood on top
// of a menu that was open over its line, and in a dialog while a field of the
// dialog had the focus; a transform of the text's block was only guessed at.

const root = document.getElementById('root');
const sel = getSelection();
const css = 'position:absolute;left:20px;top:20px;width:300px;margin:0;font:28px/40px Arial;color:#000;background:#fff;';
const at = (x, y) => { const p = getPixel(Math.round(x), Math.round(y)); return [p.r, p.g, p.b]; };
const dark = (x, y) => at(x, y).every((c) => c < 110);
const blue = (x, y) => { const [r, , b] = at(x, y); return b - r > 30; };
/** Whether something dark stands in a column of three pixels about x. */
const caretNear = (x, y) => [-1, 0, 1, 2].some((d) => dark(x + d, y));
const show = () => { advanceTime(20); flush(); };
const caretAt = (node, offset) => { const r = document.createRange(); r.setStart(node, 0); r.setEnd(node, offset); return r.getBoundingClientRect(); };

// --- a menu over the caret, and over a selection ---
root.innerHTML = `<div id="ed" contenteditable="true" style="${css}outline:none">one two</div>
    <div id="menu" style="position:fixed;z-index:5;left:0;top:0;width:400px;height:100px;background:#fff" hidden></div>
    <input id="field" style="position:fixed;left:0;top:300px">`;
flush();
const ed = document.getElementById('ed'), text = ed.firstChild, menu = document.getElementById('menu');
ed.focus();
sel.collapse(text, 7);
show();
const end = caretAt(text, 7), midway = end.top + end.height / 2;
assert(caretNear(end.right, midway), 'the caret is there');
menu.hidden = false;
show();
assert(!caretNear(end.right, midway), 'and under what is over the text');
menu.hidden = true;
show();
assert(caretNear(end.right, midway), 'there again');

document.getElementById('field').focus();
sel.collapse(text, 7);
show();
assert(document.activeElement.id !== 'field' || !caretNear(end.right, midway), 'none while something else has the focus');

ed.focus();
sel.setBaseAndExtent(text, 0, text, 7);
show();
assert(blue(end.left + 60, end.top + 3), 'what is selected is marked');
menu.hidden = false;
show();
assert(!blue(end.left + 60, end.top + 3), 'under what is over it');
menu.hidden = true;

// --- a selection over blocks: each marks its own, cut where it is cut ---
root.innerHTML = `<div style="${css}height:60px;overflow:hidden"><p style="margin:0">first <b>bold</b></p><p style="margin:0">second</p><p style="margin:0">third</p></div>`;
flush();
const [p1, p2, p3] = root.querySelectorAll('p');
sel.setBaseAndExtent(p1.firstChild, 0, p3.firstChild, 5);
show();
assert(blue(23, 25) && blue(caretAt(p1.querySelector('b').firstChild, 2).right, 25), 'the first line, its bold too');
assert(blue(23, 70), 'as much of the second as shows');
assert(!blue(23, 90) && !blue(23, 110), 'and nothing past the edge');

// --- moved and scaled with its block, and taken along by a scroll ---
root.innerHTML = `<div id="box" style="${css}height:80px;overflow:auto"><div id="big" style="transform:scale(2);transform-origin:0 0;width:100px">abc</div><div style="height:400px"></div></div>`;
flush();
const abc = document.getElementById('big').firstChild;
sel.setBaseAndExtent(abc, 0, abc, 3);
show();
assert(blue(24, 30) && blue(24, 85), 'as tall as the text is drawn');
document.getElementById('box').scrollTop = 40;
show();
assert(blue(24, 30) && !blue(24, 75), 'scrolled with it');
sel.removeAllRanges();
show();
assert(!blue(24, 30), 'and gone with the selection');
root.innerHTML = '';
