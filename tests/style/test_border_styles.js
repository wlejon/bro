// The strips a border's style is drawn in, and their shades, as Chrome draws them.
const holder = document.createElement('div');
holder.style.cssText = 'position:fixed;left:0;top:0;width:900px;height:600px;background:#fff;z-index:9999';
document.body.appendChild(holder);
const box = (css) => {
  const el = document.createElement('div');
  el.style.cssText = 'position:absolute;box-sizing:border-box;left:0;top:0;width:60px;height:60px;' + css;
  holder.replaceChildren(el);
  flush();
  return getPixels(0, 0, 80, 80);
};
const at = (p, x, y) => [...p.data.slice((y * p.width + x) * 4, (y * p.width + x) * 4 + 3)].join();
// Colours inward from the side, each with how many pixels it takes.
const runs = (width, pixel) => {
  const out = [];
  for (let k = 0; k < width; ++k) { const c = pixel(k); if (out.length && out.at(-1)[0] === c) ++out.at(-1)[1]; else out.push([c, 1]); }
  return out.map(([c, n]) => c + ' x' + n).join('  ');
};
const same = (what, got, want) => assert(got === want, `${what}: ${got}, not ${want}`);

const base = '51,102,221', dark = '31,63,137', light = '59,118,255', none = '255,255,255';
const strips = {
  double: (w) => { const line = Math.round(w / 3); const s = w < 3 ? [[base, w]] : [[base, line], [none, w - 2 * line], [base, line]]; return [s, s]; },
  groove: (w) => (w < 2 ? [[[base, 1]], [[base, 1]]] : [[[dark, Math.ceil(w / 2)], [light, Math.floor(w / 2)]], [[light, Math.ceil(w / 2)], [dark, Math.floor(w / 2)]]]),
  ridge: (w) => (w < 2 ? [[[base, 1]], [[base, 1]]] : [[[light, Math.ceil(w / 2)], [dark, Math.floor(w / 2)]], [[dark, Math.ceil(w / 2)], [light, Math.floor(w / 2)]]]),
  inset: (w) => [[[dark, w]], [[light, w]]],
  outset: (w) => [[[light, w]], [[dark, w]]],
};
const words = (s) => s.map(([c, n]) => c + ' x' + n).join('  ');
for (const [style, of] of Object.entries(strips)) for (const w of [1, 2, 3, 4, 5, 7, 8, 10]) {
  const p = box(`border:${w}px ${style} #36d`), [first, last] = of(w);
  same(`${style} ${w}px, top`, runs(w, (k) => at(p, 30, k)), words(first));
  same(`${style} ${w}px, left`, runs(w, (k) => at(p, k, 30)), words(first));
  same(`${style} ${w}px, bottom`, runs(w, (k) => at(p, 30, 59 - k)), words(last));
  same(`${style} ${w}px, right`, runs(w, (k) => at(p, 59 - k, 30)), words(last));
}

// Near black there is nothing to darken, near white nothing to lighten.
for (const [color, d, l] of [['black', '84,84,84', '168,168,168'], ['#fff', '171,171,171', none], ['#808080', '44,44,44', '212,212,212'],
  ['#222', '0,0,0', '118,118,118'], ['#eee', '154,154,154', '238,238,238']]) {
  const p = box(`border:8px groove ${color}`);
  same(`${color}, dark`, at(p, 30, 1), d);
  same(`${color}, light`, at(p, 30, 6), l);
}

// Sides of one see-through colour are one shape: the corner where they meet is no lighter.
{
  const p = box('border:10px solid rgba(0,80,200,0.4);border-right-width:6px');
  for (const k of [1, 4, 8]) same(`the corner at ${k}`, at(p, k, k), at(p, 30, 4));
}
// Rounded, a style's strips follow the corner.
{
  const p = box('border:10px groove #36d;border-radius:50%');
  same('a ring, outer', at(p, 2, 30), dark);
  same('a ring, inner', at(p, 7, 30), light);
  same('a ring, outside its corner', at(p, 2, 2), none);
}
holder.remove();
console.log('test_border_styles OK');
