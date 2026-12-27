// Widths and heights an aspect-ratio gives from what is around the box and in
// it. Chromium's numbers.
const box = (style, inner = '') => `<div style="box-sizing:content-box;${style}">${inner}</div>`;
const size = (html, want, what) => {
    document.body.innerHTML = html;
    const r = document.body.firstElementChild.getBoundingClientRect(), got = [r.width, r.height].join();
    assert(got === want, `${what}: ${got}, not ${want}`);
};
const share = box('height:50%;aspect-ratio:2/1');
size(box('display:inline-block;height:70px', share), '70,70', 'a share of a block\'s height');
size(box('display:inline-flex;height:70px', share), '70,70', 'a share of a row\'s height');
size(box('display:inline-grid', box('min-height:60px;aspect-ratio:1')), '60,60', 'a grid item\'s least height');

// The margin after its last child is no part of a height the ratio gives.
const last = (height) => box('margin-bottom:15px;height:' + height);
size(box('width:30px;aspect-ratio:1', last('25px')), '30,30', 'a margin past the ratio\'s height');
size(box('width:30px;aspect-ratio:1', last('45px')), '30,45', 'contents past it');
size(box('width:30px;aspect-ratio:1;overflow:clip', last('45px')), '30,45', 'contents past it, clipped');
size(box('width:30px;aspect-ratio:1;display:flow-root', last('45px')), '30,60', 'a margin that is held in');

// Clipping alone starts no formatting context: margins and floats go through.
size(box('overflow:clip', box('margin:9px 0;height:5px')), `${innerWidth},5`, 'margins through a clip');
size(box('overflow:clip', box('float:left;width:10px;height:20px')), `${innerWidth},0`, 'a float in a clip');
console.log('ratio through heights ok');
