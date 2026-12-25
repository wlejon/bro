// ctx.drawElementImage: an element of the page, drawn on a canvas.

const canvas = document.createElement('canvas');
canvas.width = 200;
canvas.height = 100;
document.body.appendChild(canvas);
const ctx = canvas.getContext('2d');
const host = document.createElement('div');
host.style.cssText = 'position:absolute;left:-5000px;top:0';
document.body.appendChild(host);

const make = (html) => {
    host.innerHTML = html;
    ctx.reset();
    return host.firstElementChild;
};
const pixel = (x, y) => Array.from(ctx.getImageData(x, y, 1, 1).data);
const near = (p, r, g, b, a = 255) => [r, g, b, a].every((v, i) => Math.abs(p[i] - v) <= 3);
const ink = (x, y, w, h) => {
    const d = ctx.getImageData(x, y, w, h).data;
    let n = 0;
    for (let i = 3; i < d.length; i += 4) if (d[i] > 128) ++n;
    return n;
};

const BOX = 'box-sizing:content-box;width:20px;height:20px;border:5px solid rgb(0,0,255);background:rgb(255,0,0)';
const CHILD = '<i style="position:absolute;left:0;top:0;width:10px;height:10px;background:rgb(0,255,0)"></i>';

// Its border box at the place, what is positioned in it with it.
let el = make(`<div style="position:relative;margin:7px;${BOX}">${CHILD}</div>`);
ctx.drawElementImage(el, 40, 10);
assert(near(pixel(41, 11), 0, 0, 255), `the border: ${pixel(41, 11)}`);
assert(near(pixel(47, 17), 0, 255, 0), `a positioned child: ${pixel(47, 17)}`);
assert(near(pixel(60, 30), 255, 0, 0), `the background: ${pixel(60, 30)}`);
assert(near(pixel(38, 11), 0, 0, 0, 0) && near(pixel(71, 20), 0, 0, 0, 0), 'and nothing beside it');

// At another size, and under the context's transform and alpha.
ctx.reset();
ctx.drawElementImage(el, 0, 0, 60, 90);
assert(near(pixel(4, 40), 0, 0, 255) && near(pixel(55, 40), 0, 0, 255) && near(pixel(30, 85), 0, 0, 255), 'stretched');
ctx.reset();
ctx.translate(100, 0);
ctx.scale(2, 2);
ctx.globalAlpha = 0.5;
ctx.drawElementImage(el, 0, 0);
assert(near(pixel(140, 40), 255, 0, 0, 128), `transform and alpha: ${pixel(140, 40)}`);
assert(near(pixel(158, 58), 0, 0, 255, 128) && near(pixel(161, 58), 0, 0, 0, 0), 'twice the size');

// Its opacity is drawn, its transform is not.
el = make(`<div style="${BOX};opacity:0.5;transform:translate(50px,50px)"></div>`);
ctx.drawElementImage(el, 0, 0);
assert(near(pixel(15, 15), 255, 0, 0, 128), `opacity, in place: ${pixel(15, 15)}`);

// Text and MathML, the larger the more of it.
for (const html of ['<p style="margin:0;font:20px sans-serif">Text</p>',
                    '<math style="font-size:20px"><mfrac><mi>a</mi><mrow><mi>b</mi><mo>+</mo><mn>1</mn></mrow></mfrac></math>']) {
    el = make(html);
    ctx.drawElementImage(el, 0, 0);
    const once = ink(0, 0, 200, 100);
    ctx.reset();
    ctx.scale(2, 2);
    ctx.drawElementImage(el, 0, 0);
    const twice = ink(0, 0, 200, 100);
    assert(once > 20 && twice > once * 2, `<${el.localName}>: ${once} and ${twice}`);
}

// A canvas in it.
el = make('<div><canvas width="20" height="20" style="display:block"></canvas></div>');
const inner = el.firstElementChild.getContext('2d');
inner.fillStyle = 'rgb(0,200,0)';
inner.fillRect(0, 0, 20, 20);
ctx.drawElementImage(el, 10, 10);
assert(near(pixel(20, 20), 0, 200, 0), `a canvas in it: ${pixel(20, 20)}`);

const thrown = (f) => {
    try {
        f();
    } catch (e) {
        return e.name;
    }
    return '';
};
el = make('<div style="display:none">x</div>');
assert(thrown(() => ctx.drawElementImage(el, 0, 0)) === 'InvalidStateError', 'one that is not rendered');
assert(thrown(() => ctx.drawElementImage(document.createElement('p'), 0, 0)) === 'InvalidStateError', 'nor in the document');
assert(thrown(() => ctx.drawElementImage({}, 0, 0)) === 'TypeError', 'no element');
assert(thrown(() => ctx.drawElementImage(host)) === 'TypeError', 'no place');
console.log('test_draw_element: OK');
