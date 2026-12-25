// `zoom`: lengths scale with it, nested ones multiply, script reads its own
// element's lengths unzoomed and the page's rectangle as it is shown.
const is = (got, want, what) => assert(String(got) === String(want), `${what}: ${got}, not ${want}`);
const $ = (id) => document.getElementById(id);
document.body.innerHTML = `<style>*{margin:0;padding:0;box-sizing:content-box} body{font-size:10px}</style>
<div id=a style="zoom:2;width:100px;height:50px;border:1px solid"><div id=b style="zoom:1.5;width:10em;height:20px"></div></div>
<div id=c style="width:100px;height:20px">x</div>`;
flush();
const box = (id) => { const r = $(id).getBoundingClientRect(); return `${r.width}x${r.height}`; };
is(box('a'), '204x104', 'the rectangle is in page px');
is([$('a').offsetWidth, $('a').offsetHeight, $('a').clientWidth], '102,52,100', 'offset and client sizes are its own');
is(getComputedStyle($('a')).width, '100px', 'a computed length is its own too');
is(box('b'), '300x60', 'a zoom in a zoom');
is([$('a').currentCSSZoom, $('b').currentCSSZoom, $('c').currentCSSZoom], '2,3,1', 'currentCSSZoom');
is(box('c'), '100x20', 'none beside it');
$('a').style.zoom = 1; flush();
is([box('a'), box('b')].join(' '), '102x52 150x30', 'and it can be taken off');
console.log('zoom values ok');
