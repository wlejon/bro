// Boxes cut into pieces: decorated paragraphs over columns, breaks before and
// inside, orphans and widows, column-fill, and an inline box over two lines.
const is = (got, want, what) => assert(String(got) === String(want), `${what}: ${got}, not ${want}`);
const at = (x, y) => { const p = getPixel(Math.round(x), Math.round(y)); return [p.r, p.g, p.b].join(); };
const $ = (id) => document.getElementById(id);
const show = (css, html) => { document.body.innerHTML = `<style>*{margin:0;padding:0;box-sizing:border-box} body{background:#fff;font:16px/20px monospace} ${css}</style>${html}`; flush(); };
const place = (id) => { const r = $(id).getBoundingClientRect(); return `${r.x},${r.y}`; };

const rows = (n) => Array.from({ length: n }, (_, i) => `<i id=r${i}></i>`).join('');
const cols = '#m{width:400px;column-count:2;column-gap:0} i{display:block;height:40px} ';
show(cols + '#r1{break-before:column}', `<div id=m>${rows(3)}</div>`);
is([place('r0'), place('r1'), place('r2')].join(' '), '0,0 200,0 200,40', 'a break before');
show(cols + '#k{break-inside:avoid}', `<div id=m><i id=r0></i><div id=k><i id=k0></i><i id=k1></i></div></div>`);
is([place('k0').split(',')[0], place('k1').split(',')[0]], '200,200', 'none inside');
show(cols + '#m{height:120px;column-fill:auto}', `<div id=m>${rows(4)}</div>`);
is([place('r2'), place('r3')].join(' '), '0,80 200,0', 'filled in turn');

const text = 'a<br>b<br>c<br>d<br>e';
const lineOf = (n) => { const r = document.createRange(), t = $('p').childNodes[n * 2]; r.setStart(t, 0); r.setEnd(t, 1); const b = r.getBoundingClientRect(); return b.x >= 200 ? 1 : 0; };
show('#m{width:400px;height:80px;column-count:2;column-gap:0;column-fill:auto} #p{orphans:1;widows:1}', `<div id=m><p id=p>${text}</p></div>`);
is([0, 1, 2, 3, 4].map(lineOf), '0,0,0,0,1', 'one line left over');
show('#m{width:400px;height:80px;column-count:2;column-gap:0;column-fill:auto} #p{orphans:1;widows:2}', `<div id=m><p id=p>${text}</p></div>`);
is([0, 1, 2, 3, 4].map(lineOf), '0,0,0,1,1', 'widows: 2 takes one more');

// A background goes on in the next column; its border is not closed between.
const deco = '#m{width:400px;height:80px;column-count:2;column-gap:0;column-fill:auto} #p{background:rgb(0,200,0);border:4px solid rgb(200,0,0);orphans:1;widows:1;';
show(deco + '}', `<div id=m><p id=p>${text}</p></div>`);
is([at(100, 30), at(300, 5), at(2, 30)].join(' '), '0,200,0 0,200,0 200,0,0', 'both pieces painted, the cut one open at the top');
show(deco + 'box-decoration-break:clone}', `<div id=m><p id=p>${text}</p></div>`);
is(at(300, 2), '200,0,0', 'cloned, each has its own border');

// The inline box: no edge where the line broke.
show('#w{width:100px} b{border:3px solid rgb(0,0,200)}', '<div id=w><b id=b>aaaaaaaa bbbbbbbb</b></div>');
const [one, two] = $('b').getClientRects();
is([at(one.x + 1, one.y + 10), at(two.right - 2, two.y + 10)].join(' '), '0,0,200 0,0,200', 'its two ends');
assert(at(two.x + 0.5, two.y + 10) !== '0,0,200', 'open where it goes on');
console.log('fragments ok');
