// Font sizes by every kind of length, a column-flow grid as wide as its
// columns, and table columns that keep the width they are given.
const $ = (s) => document.querySelector(s), is = (got, want, what) => assert(String(got) === String(want), `${what}: ${got}, not ${want}`);
const vw = innerWidth / 100, vh = innerHeight / 100, px = (v) => +v.toFixed(3) + 'px';
const size = (css, parent = '20px') => { document.body.innerHTML = `<div style="font-size:${parent}"><p id=p style="margin:0;font-size:${css}">Words</p></div>`; flush(); return px(parseFloat(getComputedStyle($('#p')).fontSize)); };
for (const [css, want] of [['56px', 56], ['calc(20px + 36px)', 56], ['clamp(28px, 5vw, 56px)', Math.min(56, Math.max(28, 5 * vw))], ['min(5vw, 300px)', 5 * vw], ['3vw', 3 * vw], ['2vh', 2 * vh],
    ['calc(1em + 4px)', 24], ['1.5em', 30], ['150%', 30], ['2rem', 32], ['calc(1rem * 2)', 32], ['12pt', 16], ['x-large', 24], ['larger', 24], ['1in', 96]]) is(size(css), px(want), css);

document.body.innerHTML = '<style>*{box-sizing:border-box} body{margin:0;background:#fff} h2{margin:0;font-family:Arial;width:max-content}</style><h2 id=a style="font-size:56px">Words</h2><h2 id=b style="font-size:clamp(20px, 100vw, 56px)">Words</h2>'; flush();
const ink = (e) => { const r = e.getBoundingClientRect(), d = getPixels(0, r.y | 0, Math.ceil(r.width), r.height | 0).data; let n = 0; for (let i = 0; i < d.length; i += 4) if (d[i] < 128) ++n; return n; };
assert(ink($('#a')) > 500 && Math.abs(ink($('#b')) / ink($('#a')) - 1) < 0.05, `drawn at the size it is laid out: ${ink($('#a'))}, ${ink($('#b'))}`);

document.body.innerHTML = '<div style="font-size:50px;letter-spacing:.1em;word-spacing:calc(1em + 2px)" id=o><span id=i style="font-size:10px">x</span></div>'; flush();
const s = (q) => { const c = getComputedStyle($(q)); return c.letterSpacing + ' ' + c.wordSpacing; }; is([s('#o'), s('#i')], '5px 52px,5px 52px', 'spacing is inherited as a length');

const width = (css, html) => { document.body.innerHTML = `<style>*{box-sizing:border-box} body{margin:0;font:16px Arial} i{display:block;width:20px;height:20px}</style><span id=w style="${css}">${html}</span>`; flush(); return $('#w').getBoundingClientRect().width; };
const flex = width('display:inline-flex;gap:6px', '<i></i><b>Play</b>'); assert(flex > 40, 'flex ' + flex);
is(width('display:inline-grid;grid-auto-flow:column;gap:6px', '<i></i><b>Play</b>'), flex, 'a row of columns');
is(width('display:inline-grid;grid-auto-flow:column;grid-template-rows:20px 20px;gap:6px', '<i></i><i></i><i></i>'), 46, 'two rows of them');
is(width('display:inline-grid;gap:6px', '<i></i><i></i>'), 20, 'and by rows, one column');

const cells = (html, css = '') => { document.body.innerHTML = `<style>*{box-sizing:border-box} body{margin:0;font:16px Arial} table{width:1000px;border-collapse:collapse;${css}} td{padding:0}</style><table>${html}</table>`; flush(); return [...document.querySelectorAll('td')].map((t) => t.getBoundingClientRect().width); };
let c = cells('<tr><td style="width:48px">1</td><td>Title of a song</td><td>Somebody</td><td style="width:90px">3:20</td></tr>');
is([c[0], c[3], Math.round(c[1] + c[2])], '48,90,862', 'given and not'); assert(c[1] > c[2], 'the rest by what is in them: ' + c);
c = cells('<colgroup><col style="width:100px"><col></colgroup><tr><td>a</td><td>b</td></tr>'); is(c, '100,900', 'by <col>');
c = cells('<tr><td style="width:100px">a</td><td style="width:300px">b</td></tr>'); is(c.map(Math.round), '250,750', 'all given: they share it');
c = cells('<tr><td style="width:10%">a</td><td style="width:100px">b</td><td>c</td></tr>'); is(c.map(Math.round), '100,100,800', 'with a percentage');
console.log('sizes given ok');
