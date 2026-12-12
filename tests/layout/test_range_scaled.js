// A range under an ancestor's scale maps a click by the thumb as drawn: the
// thumb's radius scales with the box, so the track's ends are where they
// show. A click on the drawn track's first and last tenth sets min and max.

document.body.style.cssText = 'margin: 0';
document.body.innerHTML =
    '<div style="position: absolute; left: 20px; top: 20px; transform: scale(2); transform-origin: 0 0">' +
    '<input id="r" type="range" min="0" max="100" step="1" style="width: 100px; height: 20px; margin: 0; padding: 0; border: 0"></div>';
flush();
const s = document.getElementById('r');
const rect = s.getBoundingClientRect();
const y = rect.top + rect.height / 2;
// Drawn: thumb radius 8 laid out, 16 shown, so the track runs from 16 to 184
// of the shown 200. A click at the shown 16 + 0.1 * 168 is 10.
for (const want of [10, 50, 90]) {
    const x = rect.left + 16 + (want / 100) * 168;
    advanceTime(600);
    click(x, y);
    flush();
    assert(Math.abs(Number(s.value) - want) <= 1, `a click ${want}% along the drawn track sets ${want} (got ${s.value})`);
}
console.log('test_range_scaled: OK');
