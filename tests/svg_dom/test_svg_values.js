// The SVG DOM's value types over the attributes they reflect.

const NS = 'http://www.w3.org/2000/svg';
const eq = (got, want, what) => assert(got === want, `${what}: ${got}, not ${want}`);
const near = (a, b, by, what) => assert(Math.abs(a - b) <= by, `${what}: ${a}, not ${b} to within ${by}`);
const throws = (name, fn, what) => {
    let e = null;
    try { fn(); } catch (x) { e = x; }
    assert(e !== null && e.name === name, `${what}: ${e === null ? 'nothing thrown' : e.name}, not ${name}`);
};

document.body.innerHTML = '<svg id="s" width="200" height="100" viewBox="0 0 200 100">'
    + '<rect id="r" x="10" width="50%" height="25%" transform="translate(1,2) rotate(90 5 5)"/>'
    + '<circle id="c"/><text id="t" x="1 2 3" rotate="10 20">abc</text>'
    + '<polyline id="p" points="1,2 3,4 5,6"/><marker id="m" orient="1turn"/></svg>';
flush();
const [s, r, c, t, p, m] = ['s', 'r', 'c', 't', 'p', 'm'].map((id) => document.getElementById(id));

// Lengths
assert(r.x instanceof SVGAnimatedLength && r.x === r.x && r.x.baseVal === r.x.baseVal, 'one object each');
eq(r.width.baseVal.value, 100, 'a percentage of the width');
eq(r.height.baseVal.value, 25, 'a percentage of the height');
eq(r.width.baseVal.unitType, SVGLength.SVG_LENGTHTYPE_PERCENTAGE, 'its unit');
eq(c.r.baseVal.valueAsString, '0', 'the value without an attribute');
eq(s.x.baseVal.value, 0, 'svg x');
r.x.baseVal.value = 30;
eq(r.getAttribute('x'), '30', 'written through');
r.x.baseVal.convertToSpecifiedUnits(SVGLength.SVG_LENGTHTYPE_PERCENTAGE);
eq(r.getAttribute('x'), '15%', 'converted');
r.setAttribute('x', '1in');
eq(r.x.baseVal.value, 96, 'read again');
throws('SyntaxError', () => { r.x.baseVal.valueAsString = 'wide'; }, 'no length');
throws('TypeError', () => { r.x.baseVal.value = NaN; }, 'NaN');
throws('NotSupportedError', () => r.x.baseVal.convertToSpecifiedUnits(0), 'no unit');
throws('NoModificationAllowedError', () => { r.x.animVal.value = 1; }, 'animVal');
eq(r.getAttribute('x'), '1in', 'unchanged by those');
r.setAttribute('width', '-5');
eq(r.width.baseVal.value, 0, 'a negative width is none');

const loose = s.createSVGLength();
loose.valueAsString = '48px';
loose.convertToSpecifiedUnits(SVGLength.SVG_LENGTHTYPE_MM);
eq(loose.valueAsString, '12.7mm', 'millimetres');

// Angles
eq(m.orientAngle.baseVal.value, 360, 'a turn');
eq(m.orientType.baseVal, SVGMarkerElement.SVG_MARKER_ORIENT_ANGLE, 'an angle');
const quarter = s.createSVGAngle();
quarter.newValueSpecifiedUnits(SVGAngle.SVG_ANGLETYPE_GRAD, 100);
eq(quarter.value, 90, 'grads');
m.setOrientToAngle(quarter);
eq(m.getAttribute('orient'), '100grad', 'setOrientToAngle');
m.setOrientToAuto();
eq(m.orientType.baseVal, SVGMarkerElement.SVG_MARKER_ORIENT_AUTO, 'setOrientToAuto');

// Lists: the items stay when the text changes.
const points = p.points;
const second = points[1];
eq(points.length, 3, 'points');
eq(second.x, 3, 'an indexed point');
p.setAttribute('points', '10 20 30 40');
eq(second.x, 30, 'a point kept through a change');
eq(points.numberOfItems, 2, 'fewer points');
second.y = 7;
eq(p.getAttribute('points'), '10 20 30 7', 'a point written');
const added = s.createSVGPoint();
added.x = 9;
assert(points.appendItem(added) === added && points[2] === added, 'the object given is the item');
assert(points.appendItem(added) !== added, 'one that is in a list goes in as a copy');
eq([...points].map((q) => q.x).join(), '10,30,9,9', 'iterated');
points.removeItem(0);
eq(p.getAttribute('points'), '30 7 9 0 9 0', 'removed');
throws('IndexSizeError', () => points.getItem(3), 'past the end');
throws('TypeError', () => points.appendItem(5), 'not a point');
p.setAttribute('points', '1,2 nonsense');
eq(points.length, 0, 'text in error is an empty list');
eq(t.x.baseVal.length, 3, 'lengths');
eq(t.rotate.baseVal[1].value, 20, 'numbers');
throws('NoModificationAllowedError', () => t.x.animVal.clear(), 'an animated list');

// Transforms
const list = r.transform.baseVal;
eq(list.length, 2, 'transforms');
eq(list[1].type, SVGTransform.SVG_TRANSFORM_ROTATE, 'a rotation');
near(list[1].matrix.e, 10, 1e-6, 'about its centre');
list[0].setTranslate(5, 6);
eq(r.getAttribute('transform'), 'translate(5 6) rotate(90 5 5)', 'a transform written');
list[0].matrix.a = 2;
eq(list[0].type, SVGTransform.SVG_TRANSFORM_MATRIX, 'its matrix written');
eq(r.getAttribute('transform'), 'matrix(2 0 0 1 5 6) rotate(90 5 5)', 'and its text');
r.setAttribute('transform', 'translate(10) scale(2)');
const whole = list.consolidate();
eq(r.getAttribute('transform'), 'matrix(2 0 0 2 10 0)', 'consolidated');
assert(list.length === 1 && list[0] === whole, 'to one');
r.setAttribute('transform', 'translate(10-20)');
eq(list[0].matrix.f, -20, 'numbers with nothing between');

// viewBox and preserveAspectRatio
s.viewBox.baseVal.width = 400;
eq(s.getAttribute('viewBox'), '0 0 400 100', 'viewBox');
s.preserveAspectRatio.baseVal.align = SVGPreserveAspectRatio.SVG_PRESERVEASPECTRATIO_XMINYMAX;
eq(s.getAttribute('preserveAspectRatio'), 'xMinYMax meet', 'preserveAspectRatio');
throws('TypeError', () => { s.preserveAspectRatio.baseVal.align = 11; }, 'no such alignment');

const matrix = s.createSVGMatrix().translate(10, 0).multiply(s.createSVGMatrix().scale(2));
const mapped = added.matrixTransform(matrix);
eq(mapped.x, 28, 'a point mapped');
eq(matrix.inverse().multiply(matrix).e, 0, 'an inverse');
eq(document.createElementNS(NS, 'svg').width.baseVal.valueAsString, '100%', 'an <svg> not in the page');
