// The open list of a select: inside the window however long it is, at the chosen
// option, scrolled by the wheel, gone through by keys and letters, and with the
// options that cannot be chosen passed over.
document.body.style.cssText = 'margin: 0; background: rgb(0, 0, 0)';
const H = window.innerHeight, n = 200;
const many = Array.from({ length: n }, (_, i) => `<option>Row ${i}</option>`).join('');
const place = (style, inner) => {
    document.body.innerHTML = `<select id="s" style="position: absolute; font: 14px sans-serif; ${style}">${inner}</select>`;
    flush();
    advanceTime(600);
    return document.getElementById('s');
};
const open = (s) => { const r = s.getBoundingClientRect(); click(r.left + 8, r.top + r.height / 2); flush(); };
const key = (name) => { keyDown(name); keyUp(name); flush(); };
/** The rows of pixels, in a column through the select's left, that are not the page's black. */
const lit = (s) => {
    const x = Math.round(s.getBoundingClientRect().left) + 3, img = frameImage(), out = [];
    for (let y = 0; y < img.height; y++) { const i = (y * img.width + x) * 4; if (img.data[i] + img.data[i + 1] + img.data[i + 2] > 60) out.push(y); }
    return out;
};

// Near the window's end the list goes up, and stays in the window.
let s = place(`left: 20px; top: ${H - 40}px; width: 120px`, '<option>one</option><option>two</option><option>three</option><option>four</option>');
open(s);
let rows = lit(s);
assert(rows[0] < H - 80 && rows[0] >= 0, `opens above its select: from ${rows[0]}`);
click(28, s.getBoundingClientRect().top - 8); flush();
assert(s.value === 'four', `the last option is next to the select: ${s.value}`);

// A long list opens at what is chosen, and Enter keeps it.
s = place('left: 20px; top: 20px; width: 120px', many);
s.selectedIndex = 150;
let changes = 0;
s.addEventListener('change', () => { changes++; });
open(s);
key('Enter');
assert(s.selectedIndex === 150 && changes === 0, 'Enter on what was chosen changes nothing');
const second = () => { const r = s.getBoundingClientRect(); click(r.left + 8, r.bottom + 30); flush(); return s.selectedIndex; };
advanceTime(600); open(s);
const at = second();
assert(at > 90 && at <= 150, `the list is scrolled to the chosen option: second row is ${at}`);

// The wheel, in the DOM's sense: +deltaY towards the end.
s.selectedIndex = 0;
advanceTime(600); open(s);
{ const r = s.getBoundingClientRect(); wheel(r.left + 8, r.bottom + 60, 4); flush(); }
const down = second();
assert(down > 4, `the wheel scrolls down: second row is ${down}`);

// Keys.
s.selectedIndex = 0;
advanceTime(600); open(s); key('End'); key('Enter');
assert(s.selectedIndex === n - 1, `End: ${s.selectedIndex}`);
advanceTime(600); open(s); key('Home'); key('PageDown'); key('Enter');
assert(s.selectedIndex > 5, `Page Down: ${s.selectedIndex}`);

// Options that cannot be chosen, groups, and letters.
s = place('left: 20px; top: 20px; width: 60px',
    '<option disabled selected>Choose a wood</option><optgroup label="Soft"><option>Pine</option><option disabled>Larch</option></optgroup>'
    + '<optgroup label="Hard"><option>Oak</option><option>Olive, from the south of the country</option></optgroup>');
open(s); key('ArrowDown'); key('ArrowDown'); key('Enter');
assert(s.value === 'Oak', `Down passes over what cannot be chosen: ${s.value}`);
advanceTime(600); open(s); key('p'); key('Enter');
assert(s.value === 'Pine', `a letter finds an option: ${s.value}`);
advanceTime(600); open(s);
{
    const r = s.getBoundingClientRect(), y = r.bottom + 6;
    click(r.left + 8, y); flush();   // "Choose a wood"
    assert(s.value === 'Pine', 'a press on what cannot be chosen chooses nothing');
    assert(getPixel(Math.round(r.right + 40), Math.round(y)).r > 100, 'the list is as wide as its longest option, and still open');
}
key('Escape');

// Taken away by the page while its list is open.
advanceTime(600); open(s);
document.body.innerHTML = '';
flush();
key('ArrowDown'); key('Enter');

// Light text and no background of its own: a list its text can be read on.
s = place('left: 20px; top: 20px; width: 120px; color: white; background: none', '<option>one</option><option>two</option><option>three</option>');
open(s);
{ const r = s.getBoundingClientRect(), p = getPixel(Math.round(r.right - 6), Math.round(r.bottom + 34)); assert(p.r + p.g + p.b < 200, `dark under light text: ${JSON.stringify(p)}`); }
key('Escape');
console.log('PASS');
