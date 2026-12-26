// Text directly inside a flex or grid container has the container's letter-spacing and
// word-spacing in its width, its widest word and its lines, as the same text in a span has.

const root = document.getElementById('root');

// Where what follows the text is, and how high the container.
function place(style, text) {
    root.innerHTML = `<div style="font:16px sans-serif;${style}">${text}<b style="width:7px;height:9px"></b></div>`;
    const box = root.firstElementChild, o = box.getBoundingClientRect(), b = box.lastElementChild.getBoundingClientRect();
    return [b.left - o.left, b.top - o.top, o.height];
}

const words = 'Hello wide words';
for (const box of ['display:flex', 'display:grid;grid-template-columns:auto auto 1fr', 'display:grid;justify-content:start', 'display:flex;flex-direction:column']) {
    for (const spacing of ['letter-spacing:4px', 'word-spacing:12px', 'letter-spacing:-1px', 'letter-spacing:0.2em;word-spacing:3px']) {
        for (const width of [400, 120, 60]) {
            const style = `${box};${spacing};width:${width}px`;
            const bare = place(style, words), held = place(style, `<span>${words}</span>`);
            assert(bare.every((v, i) => Math.abs(v - held[i]) < 0.6), `${style}: ${bare} for bare text, ${held} in a span`);
        }
    }
}
const spaced = place('display:flex;letter-spacing:4px', words)[0], plain = place('display:flex', words)[0];
assert(Math.abs(spaced - plain - 4 * words.length) < 0.6, `4 px after each letter: ${plain} and ${spaced}`);

root.innerHTML = '';
console.log('test_text_item_spacing OK');
