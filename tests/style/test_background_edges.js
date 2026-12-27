// The layers of a rounded background are clipped as one: at its edge there is
// the picture they make together and what is behind the box, and nothing of the
// lower ones on their own.
const holder = document.createElement('div');
holder.style.cssText = 'position:fixed;left:0;top:0;width:200px;height:200px;background:#fff;z-index:9999';
document.body.appendChild(holder);
const paint = (css) => {
  const el = document.createElement('div');
  el.style.cssText = 'position:absolute;box-sizing:border-box;left:5px;top:5px;width:60px;height:60px;' + css;
  holder.replaceChildren(el);
  flush();
  return getPixels(0, 0, 70, 70).data;
};
const same = (what, a, b, slack = 2) => {
  let worst = 0, at = 0;
  for (let k = 0; k < a.length; ++k) { const d = Math.abs(a[k] - b[k]); if (d > worst) { worst = d; at = k >> 2; } }
  assert(worst <= slack, `${what}: ${worst} apart at ${at % 70},${Math.floor(at / 70)}: ` +
    `${[...a.slice(at * 4, at * 4 + 3)]}, not ${[...b.slice(at * 4, at * 4 + 3)]}`);
};
const flat = (c) => `linear-gradient(${c}, ${c})`;
const round = 'border-radius:22px;';
const green = paint(round + 'background:#3a3');

same('an opaque gradient over a colour', paint(round + `background:${flat('#3a3')} #e33`), green);
same('one of many tiles over a colour', paint(round + `background:${flat('#3a3')} 5px 7px / 30px 30px #e33`), green);
same('an opaque gradient over another', paint(round + `background:${flat('#3a3')}, ${flat('#e33')}, #00f`), green);
// Half of #000 over #fff is one grey, whatever makes it.
same('a see-through gradient over a colour', paint(round + `background:${flat('rgba(0,0,0,0.5)')} #fff`), paint(round + 'background:#808080'));
same('and with a border', paint(round + `border:4px solid transparent; background:${flat('rgba(0,0,0,0.5)')} #fff`), paint(round + 'background:#808080'));

// Under a border that hides it, the background is not seen around its outside.
for (const w of [1, 3, 8]) for (const line of ['solid', 'ridge']) {
  const border = `border:${w}px ${line} #fb0;`, a = paint(round + border + 'background:#fb0'), b = paint(round + border + 'background:#00f');
  for (const y of [5, 7, 9, 11, 14, 18]) for (let x = 0; x < 35; ++x) {
    const k = (y * 70 + x) * 4;
    if (a[k] === 255 && a[k + 1] === 255 && a[k + 2] === 255) continue;   // outside
    // The outermost pixel of the row.
    assert(Math.abs(b[k + 2] - a[k + 2]) <= (w === 1 ? 60 : 3), `${w}px ${line} at ${x},${y}: ${[...b.slice(k, k + 3)]}, not ${[...a.slice(k, k + 3)]}`);
    break;
  }
}

// What is not covered still shows.
const middle = (d, x, y) => [...d.slice((y * 70 + x) * 4, (y * 70 + x) * 4 + 3)].join();
let d = paint(`background:${flat('#3a3')} no-repeat 0 0 / 30px 60px #e33`);
assert(middle(d, 15, 35) === '51,170,51' && middle(d, 50, 35) === '238,51,51', 'a gradient over half: ' + middle(d, 15, 35) + ' ' + middle(d, 50, 35));
d = paint(`border:10px solid transparent; background:${flat('#3a3')} padding-box, #e33`);
assert(middle(d, 35, 35) === '51,170,51' && middle(d, 8, 35) === '238,51,51', 'a gradient in the padding box: ' + middle(d, 35, 35) + ' ' + middle(d, 8, 35));
d = paint(`background:${flat('rgba(0,0,0,0.5)')}, ${flat('#fff')}, #e33`);
assert(Math.abs(d[(35 * 70 + 35) * 4 + 1] - 128) <= 1, 'under a see-through gradient: ' + middle(d, 35, 35));
d = paint(`background:${flat('#fff')} #36d; background-blend-mode:multiply`);
assert(middle(d, 35, 35) === '51,102,221', 'a blended gradient mixes with the colour: ' + middle(d, 35, 35));
