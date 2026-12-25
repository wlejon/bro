// letterSpacing, wordSpacing and fontKerning; and stroked text, which draws
// from masks as filled text does.
const c = document.createElement('canvas'); c.width = 400; c.height = 200; document.body.append(c); const g = c.getContext('2d');
g.font = '20px Arial'; const w = (t) => g.measureText(t).width, plain = w('one two');
assert(g.letterSpacing === '0px' && g.wordSpacing === '0px' && g.fontKerning === 'auto', 'initial');
g.letterSpacing = '5px'; assert(Math.abs(w('one two') - plain - 30) < 0.01, 'between letters, none after the last: ' + (w('one two') - plain));
g.letterSpacing = 'wide'; assert(g.letterSpacing === '5px', 'nonsense is ignored'); g.save(); g.letterSpacing = '0px'; const ab = w('ab'); g.letterSpacing = '0.5em'; assert(Math.abs(w('ab') - ab - 10) < 0.01 && g.letterSpacing === '0.5em', 'em'); g.restore(); assert(g.letterSpacing === '5px', 'restored');
g.letterSpacing = '0px'; g.wordSpacing = '12px'; assert(Math.abs(w('one two') - plain - 12) < 0.01, 'words'); g.wordSpacing = '0px';
const kerned = w('AVAVAV'); g.fontKerning = 'none'; assert(w('AVAVAV') > kerned + 1, `kerning: ${kerned}, ${w('AVAVAV')} without`); g.fontKerning = 'auto';

const extent = (draw) => { g.clearRect(0, 0, 400, 200); draw(); const d = g.getImageData(0, 0, 400, 200).data; let l = 400, r = 0, ink = 0; for (let y = 0; y < 200; ++y) for (let x = 0; x < 400; ++x) { const a = d[(y * 400 + x) * 4 + 3]; ink += a; if (a > 40) { l = Math.min(l, x); r = Math.max(r, x); } } return { l, r, ink: ink / 255 }; };
g.font = '40px Arial'; const near = extent(() => g.fillText('ill', 10, 60)); g.letterSpacing = '20px'; const far = extent(() => g.fillText('ill', 10, 60)); g.letterSpacing = '0px';
assert(Math.abs(far.r - near.r - 40) <= 1, `drawn apart: ${near.r} to ${far.r}`);

// The masked stroke against the same outline drawn as a path, which a stroke
// that lets some of what is below through still is.
g.lineWidth = 3; g.lineJoin = 'round'; g.strokeStyle = '#000'; const solid = extent(() => g.strokeText('Name 7', 20, 80));
g.strokeStyle = 'rgba(0,0,0,0.996)'; const path = extent(() => g.strokeText('Name 7', 20, 80));
assert(Math.abs(solid.l - path.l) <= 1 && Math.abs(solid.r - path.r) <= 1 && Math.abs(solid.ink / path.ink - 1) < 0.05, `the same stroke: ${JSON.stringify(solid)}, ${JSON.stringify(path)}`);
g.save(); g.translate(200, 100); g.rotate(0.6); g.strokeStyle = '#000'; const turned = extent(() => g.strokeText('Name 7', -60, 0)); g.strokeStyle = 'rgba(0,0,0,0.996)'; const turnedPath = extent(() => g.strokeText('Name 7', -60, 0)); g.restore();
assert(Math.abs(turned.ink / turnedPath.ink - 1) < 0.05, `turned: ${turned.ink}, ${turnedPath.ink}`);

// Without hinting: the width SVG text has, in proportion to the size.
assert(g.textRendering === 'auto', 'textRendering at first');
g.save(); g.textRendering = 'nonsense'; assert(g.textRendering === 'auto', 'a word that is not one');
g.textRendering = 'geometricPrecision'; g.font = '13px Arial'; const small = w('Hinting moves widths');
g.font = '130px Arial'; assert(Math.abs(w('Hinting moves widths') / 10 - small) < 0.05, `in proportion: ${small}, ${w('Hinting moves widths') / 10}`);
const holder = document.createElement('div'); holder.innerHTML = '<svg width="300" height="40"><text y="20" font-family="Arial" font-size="13">Hinting moves widths</text></svg>'; document.body.append(holder); flush();
const svgWidth = holder.querySelector('text').getComputedTextLength(); assert(Math.abs(svgWidth - small) < 0.05, `the width in an svg: ${svgWidth}, ${small}`);
g.restore(); assert(g.textRendering === 'auto', 'textRendering restored');
console.log('text spacing ok');
