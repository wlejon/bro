// What the SVG element interfaces carry: enumerations, numbers, strings, and the
// methods for text and geometry.

const NS = 'http://www.w3.org/2000/svg';
const eq = (got, want, what) => assert(got === want, `${what}: ${got}, not ${want}`);
const near = (a, b, by, what) => assert(Math.abs(a - b) <= by, `${what}: ${a}, not ${b} to within ${by}`);
const throws = (name, fn, what) => {
    let e = null;
    try { fn(); } catch (x) { e = x; }
    assert(e !== null && e.name === name, `${what}: ${e === null ? 'nothing thrown' : e.name}, not ${name}`);
};
const make = (tag, attrs = {}) => {
    const el = document.createElementNS(NS, tag);
    for (const k of Object.keys(attrs)) el.setAttribute(k, attrs[k]);
    return el;
};

// Enumerations
const gradient = make('linearGradient');
eq(gradient.spreadMethod.baseVal, SVGGradientElement.SVG_SPREADMETHOD_PAD, 'spreadMethod');
eq(gradient.gradientUnits.baseVal, SVGUnitTypes.SVG_UNIT_TYPE_OBJECTBOUNDINGBOX, 'gradientUnits');
eq(gradient.x2.baseVal.valueAsString, '100%', 'x2');
gradient.spreadMethod.baseVal = SVGGradientElement.SVG_SPREADMETHOD_REPEAT;
eq(gradient.getAttribute('spreadMethod'), 'repeat', 'written');
throws('TypeError', () => { gradient.spreadMethod.baseVal = 4; }, 'out of range');
gradient.setAttribute('spreadMethod', 'Repeat');
eq(gradient.spreadMethod.baseVal, 1, 'a word that is not one');
eq(make('feBlend', { mode: 'soft-light' }).mode.baseVal, SVGFEBlendElement.SVG_FEBLEND_MODE_SOFT_LIGHT, 'mode');

// Numbers, two of them in one attribute
const blur = make('feGaussianBlur', { stdDeviation: '3 4' });
eq(blur.stdDeviationX.baseVal, 3, 'stdDeviationX');
blur.stdDeviationY.baseVal = 5;
eq(blur.getAttribute('stdDeviation'), '3 5', 'one of the two');
blur.setStdDeviation(1, 2);
eq(blur.stdDeviationY.baseVal, 2, 'setStdDeviation');
eq(make('feDropShadow').dx.baseVal, 2, 'the value without an attribute');
eq(make('stop', { offset: '50%' }).offset.baseVal, 0.5, 'a percentage');
eq(make('stop', { offset: '5px' }).offset.baseVal, 0, 'no number');
eq(make('feTurbulence').numOctaves.baseVal, 1, 'an integer');
eq(make('feConvolveMatrix', { preserveAlpha: 'true' }).preserveAlpha.baseVal, true, 'a boolean');

// Strings
const use = make('use');
use.setAttributeNS('http://www.w3.org/1999/xlink', 'xlink:href', '#a');
eq(use.href.baseVal, '#a', 'xlink:href');
use.setAttribute('href', '#b');
eq(use.href.baseVal, '#b', 'href before it');
const g = make('g', { class: 'x y', systemLanguage: 'en, fr' });
assert(g.className instanceof SVGAnimatedString, 'className');
g.className.baseVal = 'z';
assert(g.classList.contains('z') && g.getAttribute('class') === 'z', 'className written');
eq([...g.systemLanguage].join('|'), 'en|fr', 'systemLanguage');

// Geometry
document.body.innerHTML = '<svg id="s" width="400" height="200"><rect id="r" x="10" y="20" width="30" height="40"/>'
    + '<text id="t" x="10 50" y="100" font-size="20">a <tspan id="b">bc</tspan></text></svg>';
flush();
const [s, r, t, b] = ['s', 'r', 't', 'b'].map((id) => document.getElementById(id));
near(r.getTotalLength(), 140, 0.01, 'getTotalLength');
const at = r.getPointAtLength(30);
near(at.x, 40, 0.01, 'getPointAtLength');
assert(r.isPointInFill({ x: 20, y: 30 }) && !r.isPointInFill({ x: 5, y: 30 }), 'isPointInFill');
assert(r.ownerSVGElement === s && s.ownerSVGElement === null, 'ownerSVGElement');

// Text
eq(t.getNumberOfChars(), 4, 'getNumberOfChars');
eq(b.getNumberOfChars(), 2, 'of a tspan');
near(t.getStartPositionOfChar(0).x, 10, 0.01, 'getStartPositionOfChar');
near(t.getStartPositionOfChar(0).y, 100, 0.01, 'on the baseline');
near(t.getStartPositionOfChar(1).x, 50, 0.01, 'the second x');
near(t.getEndPositionOfChar(2).x, t.getStartPositionOfChar(3).x, 0.01, 'one ends where the next starts');
near(t.getComputedTextLength(), t.getSubStringLength(0, 2) + t.getSubStringLength(2, 9), 0.01, 'getSubStringLength');
eq(t.getRotationOfChar(0), 0, 'getRotationOfChar');
const cell = t.getExtentOfChar(2);
assert(cell.width > 0 && cell.height > 10 && cell.y < 100, 'getExtentOfChar');
eq(t.getCharNumAtPosition({ x: cell.x + cell.width / 2, y: 95 }), 2, 'getCharNumAtPosition');
eq(t.getCharNumAtPosition({ x: 390, y: 10 }), -1, 'at none');
throws('IndexSizeError', () => t.getStartPositionOfChar(4), 'past the last');
throws('IndexSizeError', () => t.getSubStringLength(-1, 1), 'before the first');
t.selectSubString(2, 1);
eq(String(getSelection()), 'b', 'selectSubString');
