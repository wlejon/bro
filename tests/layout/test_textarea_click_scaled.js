// A click in a textarea or an input under an ancestor's scale puts the caret
// at the character shown under it: the point is mapped into the box's layout
// px (where the text is measured), not read as if unscaled.

document.body.style.cssText = 'margin: 0';
const wrap = document.createElement('div');
wrap.style.cssText = 'position: absolute; left: 0; top: 0; transform: scale(2); transform-origin: 0 0';
wrap.innerHTML = '<textarea id="t" style="font: 16px monospace; line-height: 20px; padding: 0; border: 0; width: 300px; height: 100px"></textarea>' +
    '<input id="i" style="font: 16px monospace; padding: 0; border: 0; width: 300px; display: block">';
document.body.appendChild(wrap);
const t = document.getElementById('t');
t.value = 'aaaaaaaaaa\nbbbbbbbbbb\ncccccccccc\ndddddddddd';
const inp = document.getElementById('i');
inp.value = '0123456789';
flush();

// Line 3 (index 2), its 5th character: layout y 2.5 lines, x 4.5 advances.
const adv = (() => { const c = document.createElement('canvas').getContext('2d'); c.font = '16px monospace'; return c.measureText('a').width; })();
const r = t.getBoundingClientRect();
click(r.left + 4.5 * adv * 2, r.top + 2.5 * 20 * 2);
flush();
const want = 22 + 4;
assert(Math.abs(t.selectionStart - want) <= 1, `textarea: the caret where the click shows (${t.selectionStart}, want ${want})`);

const ir = inp.getBoundingClientRect();
click(ir.left + 6.5 * adv * 2, ir.top + ir.height / 2);
flush();
assert(Math.abs(inp.selectionStart - 6) <= 1 || Math.abs(inp.selectionStart - 7) <= 1, `input: the caret where the click shows (${inp.selectionStart}, want 6 or 7)`);
console.log('test_textarea_click_scaled: OK');
