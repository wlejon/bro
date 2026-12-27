// An inset shadow is cast by the inside of the border: a border neither covers
// it nor, where it is see-through, shows it.
const holder = document.createElement('div');
holder.style.cssText = 'position:fixed;left:0;top:0;width:300px;height:200px;background:#fff;z-index:9999';
document.body.appendChild(holder);
const box = (css) => {
  const el = document.createElement('div');
  el.style.cssText = 'position:absolute;box-sizing:border-box;left:0;top:0;width:80px;height:80px;' + css;
  holder.replaceChildren(el);
  flush();
  const p = getPixels(0, 0, 90, 90);
  return (x, y) => [...p.data.slice((y * p.width + x) * 4, (y * p.width + x) * 4 + 3)].join();
};
const same = (what, got, want) => assert(got === want, `${what}: ${got}, not ${want}`);
const white = '255,255,255', blue = '51,102,221', green = '51,170,51';

let at = box('border:10px solid #3a3; box-shadow:inset 6px 4px 0 0 #36d');
same('the border', at(5, 40), green);
same('just inside the left border', at(12, 40), blue);
same('the shadow ends 6px in', at(15, 40), blue);
same('past it', at(17, 40), white);
same('just inside the top border', at(40, 12), blue);
same('past the top shadow', at(40, 15), white);
same('the far side has none', at(68, 40), white);

// Each side by its own width.
at = box('border:solid #3a3; border-width:4px 0 0 20px; box-shadow:inset 0 0 0 3px #36d');
for (const [x, y, want] of [[18, 40, green], [21, 40, blue], [24, 40, white], [40, 2, green], [40, 5, blue], [40, 8, white],
  [78, 40, blue], [75, 40, white], [40, 78, blue], [40, 75, white]]) same(`at ${x},${y}`, at(x, y), want);

// Nothing of it shows through a border that is not opaque.
at = box('border:10px solid transparent; box-shadow:inset 0 0 0 5px #36d');
same('under a clear border', at(5, 40), white);
same('inside a clear border', at(12, 40), blue);

// The corners are the inner ones: 30px less the border's 10.
at = box('border:10px solid transparent; border-radius:30px; box-shadow:inset 0 0 0 40px #36d');
same('outside the inner corner', at(13, 13), white);
same('within the inner corner', at(18, 18), blue);
same('along the edge', at(11, 40), blue);
