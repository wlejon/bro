// background-clip and background-origin, text as a clip, and the lines and
// strokes text is given.
const $ = (s) => document.querySelector(s), put = (css, html) => { document.body.innerHTML = `<style>*{box-sizing:content-box}body{margin:0;background:#fff} ${css}</style>${html}`; flush(); };
const at = (x, y) => { const p = getPixel(x, y); return [p.r, p.g, p.b].join(); }, is = (got, want, what) => assert(String(got) === String(want), `${what}: ${got}, not ${want}`);
const count = (x0, y0, x1, y1, test) => {
    const { data } = getPixels(x0, y0, x1 - x0, y1 - y0); let n = 0;
    for (let i = 0; i < data.length; i += 4) if (test({ r: data[i], g: data[i + 1], b: data[i + 2] })) ++n;
    return n;
};

put('div{width:40px;height:40px;border:10px solid transparent;padding:10px;background:rgb(0,200,0)} #p{background-clip:padding-box} #c{background-clip:content-box}', '<div></div><div id=p></div><div id=c></div>');
is([at(5, 5), at(5, 85), at(15, 95), at(15, 175), at(25, 185)].join(' '), '0,200,0 255,255,255 0,200,0 255,255,255 0,200,0', 'clip boxes');
put('div{width:80px;height:80px;border:10px solid transparent;border-radius:20px;background:linear-gradient(#fff,#fff) padding-box,linear-gradient(rgb(255,0,0),rgb(255,0,0)) border-box}', '<div></div>');
is([at(5, 50), at(50, 50), at(1, 1), at(12, 12)].join(' '), '255,0,0 255,255,255 255,255,255 255,0,0', 'a border of a gradient');
put('div{width:20px;height:20px;border:10px solid transparent;background:linear-gradient(90deg,rgb(255,0,0) 50%,rgb(0,0,255) 50%) no-repeat}', '<div></div>');
is([at(5, 20), at(12, 20), at(27, 20), at(35, 20)].join(' '), '255,255,255 255,0,0 0,0,255 255,255,255', 'placed in the padding box');

put('h1{margin:0;font:900 60px Arial;width:300px;height:80px;background:linear-gradient(rgb(255,0,0),rgb(255,0,0));-webkit-background-clip:text;color:transparent}', '<h1>H<b>I</b></h1>');
const red = count(0, 0, 100, 80, (p) => p.r > 200 && p.g < 60), white = count(0, 0, 100, 80, (p) => p.g > 200);
assert(red > 300 && white > 4000 && red + white > 7000, `gradient text: ${red} red, ${white} white of 8000`); is(at(250, 40), '255,255,255', 'none beside it');
put('h1{margin:0;font:900 60px Arial;color:#fff;-webkit-text-stroke:3px rgb(0,0,255)} p{margin:0;font:900 60px Arial;-webkit-text-fill-color:rgb(0,128,0);color:red}', '<h1>H</h1><p>H</p>');
const h = $('p').getBoundingClientRect(); assert(count(0, 0, 60, 70, (p) => p.b > 200 && p.r < 60) > 150, 'stroked');
assert(count(0, h.top | 0, 60, h.bottom | 0, (p) => p.g > 100 && p.r < 40) > 300 && !count(0, h.top | 0, 60, h.bottom | 0, (p) => p.r > 200 && p.g < 40), 'filled with its own colour');

// Underlines: one row or two, broken or not, lower with an offset.
const rows = (style) => {
    put(`u{font:40px Arial;color:transparent;text-decoration:underline ${style} rgb(255,0,0)}`, '<u>nnnnnn</u>'); const w = $('u').getBoundingClientRect().width | 0, out = [];
    const { data } = getPixels(2, 0, w - 4, 70);
    for (let y = 0; y < 70; ++y) {
        let n = 0;
        for (let i = y * (w - 4) * 4, end = i + (w - 4) * 4; i < end; i += 4) if (data[i] > 200 && data[i + 1] < 90) ++n;
        if (n) out.push([y, n / (w - 4)]);
    }
    return out;
};
const solid = rows('solid 2px'), twice = rows('double 2px'), dashed = rows('dashed 2px'), wavy = rows('wavy 2px'), low = rows('solid 2px;text-underline-offset:10px;--x:');
is([solid.length, solid[0][1]], '2,1', 'solid'); is([twice.length, twice.at(-1)[0] - twice[0][0]], '4,4', 'double');
assert(dashed[0][1] > 0.4 && dashed[0][1] < 0.8, 'dashed: ' + dashed[0][1]); assert(wavy.length > 4 && wavy[0][1] < 0.7, 'wavy: ' + JSON.stringify(wavy)); 
put('div{width:100px;height:40px;font-size:20px;border-radius:1em;background:#000}', '<div></div>'); is([at(2, 2), at(20, 2)].join(' '), '255,255,255 0,0,0', 'a radius in em');
put('div{width:100px;height:40px;border-radius:calc(10px + 10px);background:#000}', '<div></div>'); is([at(2, 2), at(20, 2)].join(' '), '255,255,255 0,0,0', 'and one computed');
console.log('background boxes ok');
