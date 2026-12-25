// A press beside the words puts the caret on the line it is level with, as
// every editor does, and not in the text that is nearest in a straight line.

const root = document.getElementById('root') || document.body;
root.innerHTML = `<style>#root p { margin: 8px 0; } #ed { width: 500px; font: 20px sans-serif; }</style>
<div id="ed" contenteditable="true"><p id="a">A line that is long and goes far to the right</p><p id="b">Short</p><p id="c">Another line that is long and goes far to the right</p>
<p id="d">big <span style="font-size: 40px">TALL</span> end</p><p id="e">one<br>two two two two two two two two<br>three</p>
<table><tr><td id="l" style="width: 200px">left<br>more</td><td id="r" style="width: 200px">right</td></tr></table></div>`;
flush();
const $ = (id) => document.getElementById(id);

function press(x, y) {
    mouseMove(x, y);
    mouseDown(x, y);
    mouseUp(x, y);
    flush();
    advanceTime(600);   // (two presses are not a double click)
    const s = getSelection();
    return [s.anchorNode && s.anchorNode.data, s.anchorOffset].join();
}
const boxOf = (id) => $(id).getBoundingClientRect();
const mid = (r) => r.top + r.height / 2;

assert(press(boxOf('b').left + 300, mid(boxOf('b'))) === 'Short,5', 'to the right of a short line: ' + press(boxOf('b').left + 300, mid(boxOf('b'))));
assert(press(boxOf('b').left + 300, boxOf('b').top + 2) === 'Short,5', 'and near its top');
// Above the small letters beside a tall word: on the same line, at the nearest.
const d = boxOf('d');
assert(press(d.right - 20, d.top + 6) === ' end,4', 'beside a tall word: ' + press(d.right - 20, d.top + 6));
// The first of three lines in one block.
const e = boxOf('e'), line = e.height / 3;
assert(press(e.left + 200, e.top + line / 2) === 'one,3', 'the first line: ' + press(e.left + 200, e.top + line / 2));
assert(press(e.left + 200, e.top + line * 2.5) === 'three,5', 'the third');
// A cell keeps the press to itself.
const r = boxOf('r');
assert(press(r.left + 3, r.bottom - 3).startsWith('right,'), 'a cell: ' + press(r.left + 3, r.bottom - 3));

console.log('test_caret_nearest_line: passed');
