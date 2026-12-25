// SVGSVGElement's rectangles and view, and the plain members of <a>, <script>
// and <style>.

const same = (got, want, what) => assert(got === want, `${what}: ${got}, not ${want}`);
const show = (inner) => {
    document.body.innerHTML = `<svg id="s" width="400" height="300" style="display: block">${inner}</svg>`;
    flush();
    return document.getElementById('s');
};
const thrown = (fn) => {
    try { fn(); } catch (e) { return e.name; }
    return 'nothing';
};
const area = (svg, x, y, width, height) => Object.assign(svg.createSVGRect(), { x, y, width, height });
const ids = (list) => Array.from(list, (e) => e.id).join(' ');

// Rectangles
let svg = show('<rect id="a" x="110" y="100" width="100" height="100"/><rect id="b" x="160" y="130" width="40" height="40"/>'
    + '<path id="c" stroke="blue" fill="none" stroke-width="2" d="M100 200 120 110 220 100"/>'
    + '<rect id="d" x="110" y="100" width="100" height="100" pointer-events="none"/>'
    + '<rect id="e" x="110" y="100" width="100" height="100" display="none"/>');
const over = document.getElementById('b').getBBox();
same(ids(svg.getIntersectionList(over, null)), 'a b', 'met, not the line around it');
same(ids(svg.getIntersectionList(area(svg, 105, 100, 10, 100), null)), 'a c', 'with the line');
same(ids(svg.getEnclosureList(over, null)), 'b', 'enclosed');
same(ids(svg.getIntersectionList(area(svg, 0, 0, 5, 5), null)), '', 'none');

svg = show('<g id="g"><rect id="a" width="50" height="50"/><rect id="b" x="50" width="50" height="50"/></g>'
    + '<svg x="100"><rect id="n" width="50" height="50"/></svg>');
const g1 = document.getElementById('g');
same(svg.checkIntersection(g1, area(svg, 10, 10, 80, 10)), true, 'both of a group');
same(svg.checkIntersection(g1, area(svg, 60, 10, 10, 10)), false, 'one of them');
same(svg.checkEnclosure(g1, area(svg, 0, 0, 100, 50)), true, 'all of a group');
same(ids(svg.getIntersectionList(area(svg, 0, 0, 400, 300), g1)), 'a b', 'under an element');
same(ids(svg.getIntersectionList(area(svg, 110, 10, 5, 5), null)), 'n', 'in a nested svg');
same(thrown(() => svg.checkIntersection(null, area(svg, 0, 0, 1, 1))), 'TypeError', 'no element');

svg = show('<defs><g id="k"><circle r="20"/></g></defs><use id="u" href="#k" x="50" y="50"/>'
    + '<clipPath id="low"><rect y="100" width="200" height="100"/></clipPath><rect id="cut" width="200" height="200" clip-path="url(#low)"/>');
same(ids(svg.getIntersectionList(area(svg, 50, 60, 1, 1), null)), 'u', 'a use, and not what is clipped away');
same(ids(svg.getIntersectionList(area(svg, 50, 150, 1, 1), null)), 'cut', 'what the clip leaves');

// The view
svg = show('<svg id="in"></svg>');
const inner = document.getElementById('in');
same(svg.currentScale, 1, 'currentScale');
svg.currentScale = 2;
same(svg.currentScale, 2, 'currentScale kept');
inner.currentScale = 5;
same(inner.currentScale, 1, "a nested svg's currentScale");
same(svg.currentTranslate, svg.currentTranslate, 'one object');
svg.currentTranslate.x = 42;
same(svg.currentTranslate.x, 42, 'currentTranslate kept');
same(thrown(() => { inner.currentTranslate.x = 1; }), 'NoModificationAllowedError', "a nested svg's currentTranslate");
same(inner.currentTranslate.x, 0, 'which stays');

// Selection
document.body.insertAdjacentHTML('beforeend', '<p id="p">words</p>');
getSelection().selectAllChildren(document.getElementById('p'));
inner.deselectAll();
same(getSelection().rangeCount, 0, 'deselectAll');

// Links
svg = show('<a id="x" href="http://anonymous:flabada@example.com:1234/dir/index.html?hi#some"></a>');
const a = document.getElementById('x');
const parts = {
    origin: 'http://example.com:1234', protocol: 'http:', username: 'anonymous', password: 'flabada', host: 'example.com:1234',
    hostname: 'example.com', port: '1234', pathname: '/dir/index.html', search: '?hi', hash: '#some',
};
for (const k of Object.keys(parts)) same(a[k], parts[k], k);
a.hash = '#other';
assert(a.href.baseVal.endsWith('?hi#other'), `a part set: ${a.href.baseVal}`);
a.removeAttribute('href');
a.setAttributeNS('http://www.w3.org/1999/xlink', 'xlink:href', 'http://example.com/old');
same(a.pathname, '/old', 'of xlink:href');
a.pathname = '/new';
same(a.getAttribute('xlink:href'), 'http://example.com/new', 'written there');
same(a.hasAttribute('href'), false, 'and not to href');
a.setAttribute('referrerpolicy', 'not-valid');
same(a.referrerPolicy, '', 'an unknown policy');
a.referrerPolicy = 'origin';
same(a.getAttribute('referrerpolicy'), 'origin', 'a policy set');
a.rel = 'noopener external';
same(a.relList.length, 2, 'relList');

const script = document.createElementNS('http://www.w3.org/2000/svg', 'script');
same(script.crossOrigin, null, 'crossOrigin');
script.defer = true;
same(script.hasAttribute('defer'), true, 'defer');

const image = document.createElementNS('http://www.w3.org/2000/svg', 'image');
same(image.fetchPriority, 'auto', 'fetchPriority');
image.referrerPolicy = 'origin';
same(image.getAttribute('referrerpolicy'), 'origin', "an image's policy");

// A <style> applies while its type is CSS and its media matches.
svg = show('<style id="css">#r { fill: rgb(0, 128, 0) }</style><rect id="r" width="9" height="9"/>');
const css = document.getElementById('css');
const fill = () => getComputedStyle(document.getElementById('r')).fill;
const green = 'rgb(0, 128, 0)';
same(fill(), green, 'of no type');
css.setAttribute('type', 'text/plain');
assert(fill() !== green, `of another type: ${fill()}`);
same(css.sheet, null, 'which has no sheet');
css.setAttribute('type', 'TEXT/CSS');
same(fill(), green, 'of a CSS type');
css.setAttribute('media', 'print');
assert(fill() !== green, `of other media: ${fill()}`);
css.removeAttribute('media');
same(fill(), green, 'of any media');

// Lists of dashes of two lengths blend repeated to one, none below nothing.
const r = document.getElementById('r');
const dashesAt = (frames, at) => {
    const a = r.animate({ strokeDasharray: frames }, { duration: 1000, fill: 'both' });
    a.pause();
    a.currentTime = at * 1000;
    const list = getComputedStyle(r).strokeDasharray.split(/[\s,]+/).map(parseFloat).join(' ');
    a.cancel();
    return list;
};
same(dashesAt(['5', '15 20 25'], 0.2), '7 8 9', 'one dash and three');
same(dashesAt(['0 10', '10 0 20'], 0.5), '5 5 10 10 0 15', 'two and three');
