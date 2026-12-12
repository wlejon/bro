// A select's open list under an ancestor's scale shows its rows as large as
// the select is shown: the list under scale(2) is twice as tall as the same
// list unscaled.

document.body.style.cssText = 'margin: 0; background: rgb(0, 0, 0)';
const options = '<option>one</option><option>two</option><option>three</option><option>four</option>';
document.body.innerHTML =
    `<select id="a" style="position: absolute; left: 20px; top: 20px; font: 14px sans-serif; width: 120px">${options}</select>` +
    `<div style="position: absolute; left: 200px; top: 20px; transform: scale(2); transform-origin: 0 0">` +
    `<select id="b" style="font: 14px sans-serif; width: 120px">${options}</select></div>`;
flush();

// The drawn list's height: the rows below the select, in a column inside it,
// that are not the page's black.
function listHeight(s) {
    const r = s.getBoundingClientRect();
    advanceTime(600);  // apart from the last click, not a double click
    click(r.left + r.width / 2, r.top + r.height / 2);
    flush();
    const img = frameImage();
    const x = Math.round(r.left + 6);
    let rows = 0;
    for (let y = Math.ceil(r.bottom) + 1; y < img.height; y++) {
        const i = (y * img.width + x) * 4;
        if (img.data[i] + img.data[i + 1] + img.data[i + 2] > 60) rows++;
    }
    advanceTime(600);
    click(r.left + r.width / 2, r.top + r.height / 2);  // a click on the select closes it
    flush();
    return rows;
}

const plain = listHeight(document.getElementById('a'));
const scaled = listHeight(document.getElementById('b'));
assert(plain > 40, `the list is drawn (${plain} rows)`);
assert(Math.abs(scaled / plain - 2) < 0.2, `the list under scale(2) is twice as tall (${scaled} against ${plain})`);
console.log('test_select_list_scaled: OK');
