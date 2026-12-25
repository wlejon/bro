// The caret at a point follows the transforms of what the text is in: a press
// goes to the nearest gap between the letters that are seen there, in text that
// is scaled, turned or moved, also when it is moved into a box that clips it.

const root = document.getElementById('root') || document.body;
root.innerHTML = `<style>
    .word { font: 40px sans-serif; width: max-content; margin: 10px; transform-origin: 0 0; }
    .strip { width: 300px; height: 60px; overflow: hidden; }
    .strip > div { width: 1200px; transform: translateX(-600px); }
    .strip span { display: inline-block; width: 600px; }
</style>
<div class="word" id="plain">Bakery</div>
<div class="word" id="small" style="transform: scale(.6)">Bakery</div>
<div class="word" id="moved" style="translate: 200px 0; scale: 1.5">Bakery</div>
<div class="word" id="turned" style="margin: 60px 10px 10px 100px; transform: rotate(90deg)">Bakery</div>
<div class="word" id="nested" style="margin-top: 200px; transform: scale(2)"><p style="transform: scale(.4); transform-origin: 0 0">Bakery</p></div>
<div class="word strip"><div><span>first</span><span id="second">Bakery</span></div></div>
<div class="word" id="written" contenteditable="true" style="transform: scale(.5); width: 600px">Bakery</div>`;
flush();

const textOf = (el) => (el.firstChild.nodeType === 3 ? el.firstChild : textOf(el.firstChild));
const gap = document.createRange();
for (const id of ['plain', 'small', 'moved', 'turned', 'nested', 'second']) {
    const text = textOf(document.getElementById(id)), found = [];
    for (let i = 0; i < text.data.length; i++) {
        gap.setStart(text, i);
        gap.setEnd(text, i + 1);
        const r = gap.getBoundingClientRect(), down = id === 'turned';
        for (const part of [0.2, 0.8]) {
            const at = document.caretPositionFromPoint(r.left + r.width * (down ? 0.5 : part), r.top + r.height * (down ? part : 0.5));
            found.push(at && at.offsetNode === text ? at.offset : null);
        }
    }
    assert(found.join() === '0,1,1,2,2,3,3,4,4,5,5,6', `${id}: ${found.join()}`);
}

// A press and what is typed then.
const written = document.getElementById('written'), text = textOf(written);
gap.setStart(text, 2);
gap.setEnd(text, 3);
const k = gap.getBoundingClientRect(), x = k.left + k.width * 0.8, y = k.top + k.height / 2;
mouseMove(x, y);
mouseDown(x, y);
mouseUp(x, y);
flush();
textInput('-');
flush();
assert(written.textContent === 'Bak-ery', written.textContent);

console.log('test_caret_through_transforms: passed');
