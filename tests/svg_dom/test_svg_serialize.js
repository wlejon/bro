// bro.svg.serialize: an <svg> as a file that needs nothing of its page.

document.body.innerHTML = `
<style>
    .box { fill: #ff0000; stroke: rgba(0, 0, 255, 0.5); stroke-width: 3px; }
    .moved { transform: translate(10px, 5px); }
    .soft { filter: blur(2px); mix-blend-mode: multiply; }
    #sized { width: 30px; height: 20px; }
    .label { font: italic 700 20px Arial, sans-serif; }
</style>
<svg width="0" height="0"><symbol id="icon" viewBox="0 0 10 10"><path d="M0 0H10V10Z" fill="currentColor"/></symbol>
    <linearGradient id="base"><stop offset="0" stop-color="lime"/></linearGradient>
    <linearGradient id="grade" href="#base"/></svg>
<svg id="pic" style="width: 200px; height: 100px; color: rgb(0, 128, 0)" onclick="x()">
    <style>.in { opacity: 0.25 }</style>
    <script>var never = 1;</script>
    <rect id="r" class="box in" width="40" height="30"/>
    <rect id="sized" class="moved" fill="url(#grade)"/>
    <circle id="c" class="soft" r="8"/>
    <rect id="a" width="5" height="5"><animate attributeName="width" values="5;50" dur="10s"/></rect>
    <use href="#icon" width="16" height="16"/>
    <text id="t" class="label" x="10" y="80">Hail</text>
    <text id="u" y="95" style="font-family: sans-serif">Oh</text>
</svg>`;
flush();

const pic = document.getElementById('pic');
const read = (source) => {
    const doc = new DOMParser().parseFromString(source, 'image/svg+xml');
    assert(doc.documentElement.localName === 'svg', 'it reads as an SVG document: ' + source.slice(0, 200));
    return doc;
};
const is = (got, want, what) => assert(got === want, `${what}: ${JSON.stringify(got)}, not ${JSON.stringify(want)}`);

const source = bro.svg.serialize(pic);
const doc = read(source);
const at = (id, name) => doc.getElementById(id).getAttribute(name);
const root = doc.documentElement;

is(root.getAttribute('width'), '200', 'the width a sheet gave');
is(root.getAttribute('viewBox'), '0 0 200 100', 'a viewBox');
is(root.getAttribute('onclick'), null, 'no handlers');
is(doc.querySelectorAll('style, script').length, 0, 'no sheets or scripts');

is(at('r', 'fill'), '#ff0000', 'a sheet\'s fill');
is(at('r', 'stroke'), '#0000ff', 'its stroke');
assert(Math.abs(at('r', 'stroke-opacity') - 0.5) < 0.01, 'whose alpha is an opacity');
is(at('r', 'stroke-width'), '3', 'its width');
is(at('r', 'opacity'), '0.25', 'and what the <svg>\'s own sheet says');
is(at('sized', 'width'), '30', 'a size from a sheet');
is(at('sized', 'transform'), 'matrix(1 0 0 1 10 5)', 'a transform from a sheet');
is(at('sized', 'fill'), 'url(#grade)', 'a reference');
assert(/blur\(2px\)/.test(at('c', 'style')) && /multiply/.test(at('c', 'style')), 'what has no attribute is in style: ' + at('c', 'style'));
is(at('a', 'width'), '5', 'what is animated stays as written');
assert(doc.querySelector('#a > animate'), 'with its animation');

for (const id of ['icon', 'grade', 'base'])
    assert(doc.querySelector(`defs > #${id}`), `${id}, which is elsewhere in the page, came along`);
is(doc.querySelector('#icon path').getAttribute('fill'), 'currentColor', 'a symbol keeps the user\'s colour');
is(doc.querySelector('#base stop').getAttribute('stop-color'), '#00ff00', 'a stop\'s colour');

assert(/Arial/.test(at('t', 'font-family')), 'the font is named: ' + at('t', 'font-family'));
is(at('t', 'font-size'), '20', 'with its size');
is(at('t', 'font-weight'), '700', 'its weight');
is(at('t', 'font-style'), 'italic', 'and its style');

// --- The file is drawn as the page is

document.body.insertAdjacentHTML('beforeend', '<div id="copy"></div>');
const copy = document.getElementById('copy');
copy.innerHTML = source.replace(/^<\?xml.*\?>/, '').replace(/\bid="pic"/, 'id="again"');
flush();
const boxes = (svg) => Array.from(svg.querySelectorAll('rect, circle, text'), (e) => {
    const b = e.getBBox(), m = e.getCTM();
    return [b.x, b.y, b.width, b.height, m.a, m.d, m.e, m.f].map((v) => v.toFixed(2)).join(' ');
}).join('\n');
is(boxes(document.getElementById('again')), boxes(pic), 'the same boxes');
copy.remove();

// --- Pictures and fonts

const image = document.createElementNS('http://www.w3.org/2000/svg', 'image');
const url = URL.createObjectURL(new Blob(['<svg xmlns="http://www.w3.org/2000/svg"/>'], { type: 'image/svg+xml' }));
image.setAttribute('href', url);
image.id = 'blob';
pic.appendChild(image);
const href = read(bro.svg.serialize(pic)).getElementById('blob').getAttribute('href');
assert(href.startsWith('data:image/svg+xml;base64,') && atob(href.split(',')[1]).startsWith('<svg'), 'a blob: is a data: ' + href.slice(0, 60));
image.remove();
URL.revokeObjectURL(url);

const embedded = read(bro.svg.serialize(pic, { fonts: 'embed' }));
const css = embedded.querySelector('style').textContent;
const rules = css.split('@font-face').slice(1);
assert(rules.length >= 2, 'a rule for each font: ' + rules.length);
assert(rules.some((r) => r.includes('"Arial"') && r.includes('font-weight: 700') && r.includes('font-style: italic')), 'named as the text asks');
for (const rule of rules) {
    const data = /base64,([^"]+)"/.exec(rule)[1];
    is(atob(data).slice(0, 4), 'wOF2', 'a WOFF2 file');
    assert(data.length < 60000, 'of the characters used only: ' + data.length);
}
assert(/^"embedded sans-serif", sans-serif/.test(embedded.getElementById('u').getAttribute('font-family')),
    'a keyword gets a name to be known by: ' + embedded.getElementById('u').getAttribute('font-family'));

// --- What is asked wrongly

is(bro.svg.serialize(pic, { standalone: false }), new XMLSerializer().serializeToString(pic), 'the markup as it is');
const throws = (f, what) => {
    let threw = false;
    try { f(); } catch (e) { threw = true; }
    assert(threw, what);
};
throws(() => bro.svg.serialize(document.body), 'not an <svg>');
throws(() => bro.svg.serialize(pic, { fonts: 'some' }), 'no such way with fonts');
