// MathML layout (htmlayout, layout/math) and bro.math.fromLatex.
const at = (id) => document.getElementById(id).getBoundingClientRect();
const markup = (tex, options) => bro.math.fromLatex(tex, options);
const show = (html) => {
    document.body.innerHTML = `<style>body{margin:0;font:20px/30px sans-serif} p,div{margin:0}</style>${html}`;
    flush();
};

show(`<p>text <math id=m><mfrac id=f><mn id=a>1</mn><mi id=b>x</mi></mfrac></math> <span id=s>text</span></p>`);
let m = at('m');
const say = (...ids) => JSON.stringify(Object.fromEntries(ids.map((i) => [i, at(i)])));
assert(m.width > 4 && m.width < 40 && m.height > 15, 'inline math has its content\'s size: ' + say('m'));
assert(at('a').bottom <= at('b').top, 'one over the other: ' + say('a', 'b'));
assert(m.top < at('s').bottom && m.bottom > at('s').top, 'on the line of the text: ' + say('m', 's'));
assert(getComputedStyle(document.getElementById('m')).display === 'math', 'display: math');
const element = document.getElementById('m');
assert(element instanceof MathMLElement && element.style && element.dataset, 'MathMLElement');
{
    const link = document.createElementNS('http://www.w3.org/1998/Math/MathML', 'a');
    link.href = 'https://example.com:81/path?q#part';
    assert(link instanceof MathMLAnchorElement && link instanceof MathMLElement, 'MathMLAnchorElement');
    assert(link.host === 'example.com:81' && link.hash === '#part', 'a link in mathematics has the parts of its URL');
}
element.style.color = 'red';
element.dataset.kind = 'fraction';
assert(element.getAttribute('data-kind') === 'fraction', 'dataset');

// Scripts are smaller, by math-depth.
show(`<math id=m><msup><mi id=x>x</mi><msup><mi id=y>x</mi><mi id=z>x</mi></msup></msup></math>`);
const size = (id) => parseFloat(getComputedStyle(document.getElementById(id)).fontSize);
assert(Math.abs(size('x') - 20) < 0.01 && Math.abs(size('y') - 14.2) < 0.1 && Math.abs(size('z') - 10.08) < 0.1,
    'sizes: ' + [size('x'), size('y'), size('z')]);
assert(at('y').bottom < at('x').bottom && at('y').left >= at('x').right - 1, 'raised: ' + say('x', 'y'));

// An attribute lays the formula out again.
show(`<div><math id=m display=block><mfrac id=f><mi>a</mi><mi>b</mi></mfrac></math></div>`);
m = at('m');
const f = at('f');
assert(m.width > 100 && Math.abs((f.left + f.right) / 2 - (m.left + m.right) / 2) < 1, 'centred: ' + say('m', 'f'));
document.getElementById('f').setAttribute('displaystyle', 'false');
flush();
assert(at('f').height < f.height, 'a smaller fraction: ' + f.height + ' to ' + at('f').height);

// Text taken from a formula: one line, a letter alone as the italic it shows.
show(`<p id=p>so <math><msup><mi id=x>x</mi><mn>2</mn></msup><mo>=</mo><mi>max</mi></math></p>`);
assert(document.getElementById('p').innerText === 'so x2=max', 'innerText: ' + JSON.stringify(document.getElementById('p').innerText));
getSelection().selectAllChildren(document.getElementById('p'));
assert(getSelection().toString() === 'so \u{1D465}2=max', 'copied: ' + getSelection().toString());
assert(getSelection().getRangeAt(0).toString() === 'so x2=max', 'a range is the text of the document');
getSelection().removeAllRanges();

// Fences grow with what they hold.
const height = (tex) => {
    show(markup(tex));
    return document.querySelector('mo').getBoundingClientRect().height;
};
const small = height('\\left(x\\right)'), tall = height('\\left(\\begin{matrix}1\\\\2\\\\3\\end{matrix}\\right)');
assert(tall > 2.5 * small, `a fence grows: ${small} to ${tall}`);

// LaTeX to markup.
const has = (tex, ...parts) => {
    const out = markup(tex);
    for (const p of parts) assert(out.includes(p), `${tex}: no ${p} in ${out}`);
};
assert(markup('x', { display: true }).startsWith('<math display="block"'), 'display');
assert(markup('$$x$$').startsWith('<math display="block"') && !markup('$x$').includes('display'), 'dollar signs');
has('\\frac{a}{2}', '<mfrac><mi>a</mi><mn>2</mn></mfrac>');
has('x_i^2', '<msubsup><mi>x</mi><mi>i</mi><mn>2</mn></msubsup>');
has('\\sqrt[3]{x}', '<mroot><mi>x</mi><mn>3</mn></mroot>');
has('\\sum_{i=1}^n i', '<munderover><mo>∑</mo>');
has('\\int_0^1 f', '<msubsup><mo>∫</mo><mn>0</mn><mn>1</mn></msubsup>');
has('a - b', '<mo form="infix">−</mo>');
has('a = -b', '<mo form="prefix">−</mo>');
has('\\mathbb{R}', '<mi mathvariant="double-struck">R</mi>');
has('\\text{if } x', '<mtext>if\u00a0</mtext>');
has('\\begin{cases} 1 & x > 0 \\\\ 0 & \\text{else} \\end{cases}', '<mtable', 'columnalign="left left"', '{</mo>');
has('\\begin{aligned} a &= b \\\\ &= c \\end{aligned}', 'columnalign="right left"', '<mtr>');
has('\\hat{x}', '<mover accent="true"><mi>x</mi>');
has('\\lim_{x \\to 0} \\sin x', '<munder>', '>lim</mo>', '<mi>sin</mi><mspace');
has('\\nonsense', '<merror><mtext>\\nonsense</mtext></merror>');
assert(!markup('\\frac{\\left( a').includes('undefined'), 'what is left open closes itself');

// Everything at once is painted without a fault.
show(`<div>${markup('\\left\\{\\sqrt{\\frac{\\overline{abc}}{\\hat{x}+\\widehat{abc}}}\\right\\} \\xrightarrow{n\\to\\infty} \\oint \\boxed{\\cancel{y}}', { display: true })}</div>`);
assert(document.querySelector('menclose').getBoundingClientRect().width > 10, 'enclosed');
console.log('math ok');
