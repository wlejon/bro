// drop-shadow()'s blur is the Gaussian's standard deviation, as blur()'s is;
// box-shadow's is two of them.
const holder = document.createElement('div');
holder.style.cssText = 'position:fixed;left:0;top:0;width:200px;height:200px;background:#fff;z-index:9999';
document.body.appendChild(holder);
const row = (css) => {
  const el = document.createElement('div');
  el.style.cssText = 'position:absolute;left:-100px;top:-100px;width:160px;height:400px;' + css;
  holder.replaceChildren(el);
  flush();
  const p = getPixels(60, 100, 40, 1);
  return Array.from({ length: 40 }, (_, x) => p.data[x * 4]);
};
const near = (what, a, b) => a.forEach((v, x) => assert(Math.abs(v - b[x]) <= 6, `${what}, ${x}px past the edge: ${v}, not ${b[x]}`));
const drop = row('background:#000; filter:drop-shadow(0 0 6px #000)');
near('drop-shadow 6px as box-shadow 12px', drop, row('background:#000; box-shadow:0 0 12px #000'));
near('drop-shadow 6px as blur(6px)', drop, row('background:#000; filter:blur(6px)'));
// One deviation out, a Gaussian edge has 16% left.
assert(Math.abs(drop[6] - 255 * 0.83) < 12, `6px out: ${drop[6]}`);
