// What a canvas, an image or a frame shows is cut to the rounded corners of its
// content box, and to those of what clips it, drawn in place or composited as a
// layer of its own.
const put = (html) => {
    document.body.innerHTML = `<style>*{box-sizing:content-box}body{margin:0;background:#fff;height:1000px}
        canvas,img,iframe{display:block;border:0}</style>${html}`;
    for (const c of document.querySelectorAll('canvas.red')) {
        const g = c.getContext('2d');
        g.fillStyle = '#f00';
        g.fillRect(0, 0, c.width, c.height);
    }
    flush();
};
// The red in a part of the page, in whole pixels' worth.
const area = (x, y, w, h) => {
    const { data } = getPixels(x, y, w, h);
    let sum = 0;
    for (let i = 0; i < data.length; i += 4) sum += 1 - data[i + 1] / 255;
    return sum;
};
const near = (got, want, what) => assert(Math.abs(got - want) < 12 + want * 0.002, `${what}: ${got.toFixed(1)}, not ${want.toFixed(1)}`);
const lost = (rx, ry = rx) => (1 - Math.PI / 4) * rx * ry;   // what one corner takes
const red = '<canvas class=red width=100 height=100';

put(`${red} style="border-radius:50px"></canvas>`);
near(area(0, 0, 120, 120), 10000 - 4 * lost(50), 'a round canvas');
document.querySelector('canvas').style.borderRadius = '0';
flush();
near(area(0, 0, 120, 120), 10000, 'and square again');
document.querySelector('canvas').style.borderRadius = '40px 0 20px / 10px 0 30px';
flush();
near(area(0, 0, 120, 120), 10000 - lost(40, 10) - lost(20, 30), 'corners of their own');
near(area(0, 0, 50, 50), 2500 - lost(40, 10), 'the top left one');
near(area(50, 0, 50, 50), 2500, 'the top right one');

put(`${red} style="border:10px solid #fff;border-radius:30px"></canvas>`);
near(area(0, 0, 130, 130), 10000 - 4 * lost(20), 'less within a border');

put(`<div style="width:100px;height:80px;overflow:hidden;border-radius:30px">${red}></canvas></div>`);
near(area(0, 0, 120, 120), 8000 - 4 * lost(30), 'a round box round it');
put(`<div style="width:100px;height:100px;overflow:hidden;border-radius:30px 0 0 0">${red} style="border-radius:0 0 40px 0"></canvas></div>`);
near(area(0, 0, 120, 120), 10000 - lost(30) - lost(40), 'both');
put(`<div style="width:100px;height:100px;overflow:hidden;border-radius:30px"><div style="padding:30px">${red} style="width:40px;height:40px"></canvas></div></div>`);
near(area(0, 0, 120, 120), 1600, 'away from the corners');

put(`<div style="transform:scale(2);transform-origin:0 0;width:100px">${red} style="width:50px;height:50px;border-radius:25px"></canvas></div>`);
near(area(0, 0, 120, 120), 10000 - 4 * lost(50), 'scaled');
put(`<div style="transform:scale(2);transform-origin:0 0;width:50px;height:50px;overflow:hidden;border-radius:15px">${red}></canvas></div>`);
near(area(0, 0, 120, 120), 10000 - 4 * lost(30), 'a scaled box round it');

put(`<div style="height:3000px;padding-top:200px">${red} style="border-radius:50px"></canvas></div>`);
window.scrollTo(0, 150);
flush();
assert(document.querySelector('canvas').getBoundingClientRect().y === 50, 'scrolled to');
near(area(0, 50, 120, 120), 10000 - 4 * lost(50), 'scrolled');
window.scrollTo(0, 0);

const picture = document.createElement('canvas');
picture.width = picture.height = 100;
const pen = picture.getContext('2d');
pen.fillStyle = '#f00';
pen.fillRect(0, 0, 100, 100);
put(`<img src="${picture.toDataURL()}" style="border-radius:50px">`);
assert(waitUntil(() => document.querySelector('img').complete), 'the image is loaded');
flush();
near(area(0, 0, 120, 120), 10000 - 4 * lost(50), 'an image');

put('<iframe srcdoc="<body style=\'margin:0;background:#f00\'></body>" style="width:100px;height:100px;border-radius:50px"></iframe>');
assert(waitUntil(() => { flush(); return area(0, 0, 100, 100) > 100; }), 'the frame is drawn');
near(area(0, 0, 120, 120), 10000 - 4 * lost(50), 'a frame');

put('<canvas width=100 height=100 style="border-radius:50px"></canvas>');
const gl = document.querySelector('canvas').getContext('webgl2');
if (gl) {
    gl.clearColor(1, 0, 0, 1);
    gl.clear(gl.COLOR_BUFFER_BIT);
    assert(waitUntil(() => { flush(); return area(0, 0, 100, 100) > 100; }), 'WebGL is drawn');
    near(area(0, 0, 120, 120), 10000 - 4 * lost(50), 'WebGL');
}
// A layer that moves while nothing painted round it changes is shown where it is.
for (const [size, pad] of [[40, 30], [20, 0], [40, 50]]) {
    put(`<div style="padding:${pad}px">${red} style="width:${size}px;height:${size}px"></canvas></div>`);
    near(area(pad, pad, size, size), size * size, `${size} at ${pad}`);
    near(area(0, 0, 120, 120), size * size, `${size} at ${pad}, and nowhere else`);
}
console.log(`rounded pictures ok${gl ? ', WebGL too' : ''}`);
