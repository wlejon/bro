// What a flex or grid container makes of its items' heights: a button it gives
// one reads in its middle, and a row of baseline-aligned items holds all of them.

const add = (html) => {
    const box = document.createElement('div');
    box.innerHTML = html;
    document.body.append(box);
    return box;
};
const near = (got, want, what) => assert(Math.abs(got - want) < 1.1, `${what}: ${got}, not ${want}`);

function middle(button, what) {
    const range = document.createRange();
    range.selectNodeContents(button);
    const text = range.getBoundingClientRect(), box = button.getBoundingClientRect();
    near(text.top + text.height / 2 - box.top, box.height / 2, `${what}, ${box.height} high: its text's middle`);
}

for (const [what, outer] of [
    ['in a row', 'display: flex'],
    ['in a row of a set height', 'display: flex; height: 58px'],
    ['in a row that wraps', 'display: flex; flex-wrap: wrap'],
    ['in a column, grown', 'display: flex; flex-direction: column; height: 120px'],
    ['in a grid', 'display: grid; grid-template-columns: 1fr 1fr'],
]) {
    const box = add(`<div style="${outer}"><button style="flex-grow: 1">Play</button><div class=beside style="height: 58px">x</div></div>`);
    const button = box.querySelector('button'), beside = box.querySelector('.beside');
    assert(button.getBoundingClientRect().height > 50, `${what}: it is given a height`);
    middle(button, what);
    flush();
    middle(button, `${what}, painted`);
    button.textContent = 'Stop it';
    middle(button, `${what}, other words`);
    beside.textContent = 'y';
    flush();
    middle(button, `${what}, its neighbour's words`);
    beside.style.height = '40px';
    middle(button, `${what}, a lower neighbour`);
    beside.style.height = '90px';
    middle(button, `${what}, a higher one`);
    box.remove();
}

const both = add(`<div style="display: flex; flex-direction: column; width: 227px; font: 14px sans-serif">
    <div class=row style="display: flex; gap: 10px; align-items: baseline"><b style="font-size: 26px; white-space: nowrap">13 dB</b><span>louder over here than it is over there</span></div>
    <button>below</button></div>`);
const row = both.querySelector('.row').getBoundingClientRect(), words = both.querySelector('span').getBoundingClientRect();
assert(words.height > 25, 'the words wrap');
near(row.bottom, words.bottom, 'the row ends where they do');
near(both.querySelector('button').getBoundingClientRect().top, row.bottom, 'and the button is below');
both.remove();
