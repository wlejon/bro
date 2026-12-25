// An item with auto margins keeps the place they give it when the line is
// taller than the item and stretches it.

const root = document.getElementById('root') || document.body;
root.innerHTML = `<style>.f { display: flex; width: 600px; font: 12px/16px sans-serif; } .f span { width: 100px; }</style>
<div class="f" style="min-height: 40px"><span id="mid" style="margin: 0 auto">1</span></div>
<div class="f" style="height: 40px"><span id="end" style="margin-left: auto">1</span></div>
<div class="f"><span id="beside" style="margin-left: auto">1</span><div style="height: 50px; width: 200px"></div></div>
<div class="f"><span id="level" style="margin: 0 auto">1</span></div>`;
flush();
const left = root.querySelector('.f').getBoundingClientRect().left;

function check(when) {
    for (const [id, x, h] of [['mid', 250, 40], ['end', 500, 40], ['beside', 300, 50], ['level', 250, 16]]) {
        const b = document.getElementById(id).getBoundingClientRect();
        assert(Math.abs(b.left - left - x) < 0.1 && Math.abs(b.height - h) < 0.1, `${when}: ${id} at ${b.left - left}, ${b.height} high`);
    }
}
check('at first');
document.getElementById('mid').textContent = '2';
flush();
check('after a change');

console.log('test_flex_auto_margin_stretched: passed');
