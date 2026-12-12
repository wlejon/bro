// A block a grid stretches to its row is laid out twice in a pass, and
// re-visits its children. A child the first visit already asked the same
// question, afresh, keeps the answer it gave: a canvas (its height from its
// attribute, no content) in a fixed-height box in the shorter column came out
// 0 tall, the second visit asked with its box cleared and handed back as
// already answered.

const root = document.getElementById('root');
root.innerHTML =
    '<style>' +
    '.cols { display: grid; grid-template-columns: 1.5fr 1fr; gap: 16px; width: 1240px; }' +
    'section { border: 1px solid #333; padding: 16px; }' +
    '.tall { height: 700px; }' +
    '.preview { position: relative; height: 210px; overflow: hidden; }' +
    '.preview canvas { display: block; }' +
    '</style>' +
    '<div class="cols">' +
    '<section><div class="tall">workshop</div></section>' +
    '<section><div class="preview" id="preview"></div><div>contracts</div></section>' +
    '</div>';
flush();

const preview = document.getElementById('preview');
const canvas = document.createElement('canvas');
canvas.setAttribute('height', '210');
preview.appendChild(canvas);
canvas.setAttribute('width', String(Math.round(preview.getBoundingClientRect().width)));
flush();
const height = canvas.getBoundingClientRect().height;
console.log(JSON.stringify({ height }));
assert(Math.abs(height - 210) < 0.5, `the canvas keeps its intrinsic height (${height})`);
console.log('test_block_revisit_keeps_answer: OK');
