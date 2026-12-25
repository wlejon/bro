// What SVG draws, by its pixels: markers, patterns, gradients, <use>, images,
// and filters on SVG and on HTML. Each case has a 100 by 100 cell of the page.

const cases = [];

function near(a, b, by) {
    return Math.abs(a[0] - b[0]) <= by && Math.abs(a[1] - b[1]) <= by && Math.abs(a[2] - b[2]) <= by;
}

// `checks`: [x, y, [r, g, b], what] in the cell.
function add(html, checks) { cases.push({ html, checks }); }
function svg(inner, checks) {
    add('<svg width="100" height="100" style="display:block">' + inner + '</svg>', checks);
}

const WHITE = [255, 255, 255], BLACK = [0, 0, 0], RED = [255, 0, 0], GREEN = [0, 128, 0], BLUE = [0, 0, 255];

// An arc is one command: one marker at its end, none along it.
svg('<marker id="m1" markerUnits="userSpaceOnUse" markerWidth="12" markerHeight="12" refX="6" refY="6">' +
    '<rect width="12" height="12" fill="green"/></marker>' +
    '<path d="M10 50A40 40 0 0 1 90 50L90 90" fill="none" marker-mid="url(#m1)"/>',
    [[90, 50, GREEN, 'a mid marker at the end of an arc'], [50, 10, WHITE, 'no marker along an arc']]);

// A stroke that does not scale gives its markers the width it has on screen.
svg('<marker id="m2" orient="0" refY="5" markerWidth="10" markerHeight="10"><rect width="10" height="10" fill="green"/></marker>' +
    '<line x2="10" y1="5" y2="5" vector-effect="non-scaling-stroke" stroke="red" stroke-width="10" marker-start="url(#m2)" transform="scale(10)"/>',
    [[50, 50, GREEN, 'a marker by a stroke that does not scale'], [95, 95, GREEN, 'as wide as that stroke']]);

// Ten thousand tiles reach the far corner.
svg('<pattern id="p1" width="1" height="1" patternUnits="userSpaceOnUse"><rect width="1" height="1" fill="green"/></pattern>' +
    '<rect width="100" height="100" fill="url(#p1)"/>',
    [[2, 2, GREEN, 'a fine pattern'], [97, 97, GREEN, 'a fine pattern at the far corner']]);

// currentColor in a stop is the stop's.
svg('<linearGradient id="g1" color="blue"><stop stop-color="currentColor"/></linearGradient>' +
    '<rect width="100" height="100" color="red" fill="url(#g1)"/>',
    [[50, 50, BLUE, 'currentColor of a stop']]);

// What the template says itself stays so.
svg('<defs><g id="u1"><rect width="50" height="100" fill="black"/><rect x="50" width="50" height="100"/></g></defs>' +
    '<use href="#u1" fill="red"/>',
    [[25, 50, BLACK, 'a fill set in the template'], [75, 50, RED, 'a fill from the use']]);

const picture = "data:image/svg+xml," + encodeURIComponent(
    '<svg xmlns="http://www.w3.org/2000/svg" width="20" height="20"><rect width="20" height="20" fill="green"/></svg>');
svg('<image href="' + picture + '" width="100" height="50" preserveAspectRatio="none"/>' +
    '<image href="' + picture + '" y="50" width="100" height="50" preserveAspectRatio="xMinYMid"/>',
    [[96, 25, GREEN, 'an SVG picture stretched'], [25, 75, GREEN, 'an SVG picture at the left'],
     [75, 75, WHITE, 'and only there']]);

// Every step of a list of filters.
svg('<filter id="f1" x="0" y="0" width="1" height="1"><feFlood flood-color="blue"/></filter>' +
    '<rect width="100" height="100" fill="red" filter="url(#f1) invert(1)"/>',
    [[50, 50, [255, 255, 0], 'a <filter>, then a function']]);
svg('<filter id="f2" x="0" y="0" width="1" height="1"><feOffset dx="50"/></filter>' +
    '<rect width="50" height="100" fill="red" style="filter: invert(1) url(#f2)"/>' +
    '<rect width="100" height="20" fill="green" filter="url(#nothing)"/>',
    [[75, 50, WHITE, 'cut to the region'], [25, 50, WHITE, 'moved out of it'],
     [50, 10, GREEN, 'a reference to no filter']]);

// A function filters the stroke too, which is outside the box of a line.
svg('<line x1="10" x2="90" y1="50" y2="50" stroke="green" stroke-width="40" filter="brightness(1)"/>',
    [[50, 35, GREEN, 'the stroke above a line'], [50, 65, GREEN, 'and below it']]);

// The colour of a shadow is sRGB, wherever the filter works.
svg('<filter id="f3" filterUnits="userSpaceOnUse" x="0" y="0" width="100" height="100">' +
    '<feDropShadow dx="50" dy="0" stdDeviation="0" flood-color="#808080"/></filter>' +
    '<rect width="40" height="100" fill="red" filter="url(#f3)"/>',
    [[20, 50, RED, 'what casts a shadow'], [70, 50, [128, 128, 128], 'its shadow']]);

// CSS comes before the attribute.
svg('<style>#fl { flood-color: green }</style><filter id="f4" x="0" y="0" width="1" height="1">' +
    '<feFlood id="fl" flood-color="red"/></filter><rect width="100" height="100" filter="url(#f4)"/>',
    [[50, 50, GREEN, 'flood-color from a sheet']]);

// Without a light, nothing.
svg('<filter id="f5" x="0" y="0" width="1" height="1"><feDiffuseLighting lighting-color="red"/></filter>' +
    '<rect width="100" height="100" fill="blue" filter="url(#f5)"/>',
    [[50, 50, WHITE, 'lighting without a light']]);

// A level line is part of the box of its group.
svg('<filter id="f6" x="0" y="0" width="1" height="1"><feFlood flood-color="green"/></filter>' +
    '<g filter="url(#f6)" stroke="red"><rect width="20" height="100"/><line x2="100" y1="50" y2="50"/></g>',
    [[80, 20, GREEN, 'the box of a group with a level line']]);

// <feImage> of an element has its origin at the subregion's corner.
svg('<defs><rect id="r1" x="10" y="10" width="30" height="30" fill="green"/></defs>' +
    '<filter id="f7" filterUnits="userSpaceOnUse" x="40" y="40" width="60" height="60"><feImage href="#r1"/></filter>' +
    '<rect width="100" height="100" fill="red" filter="url(#f7)"/>',
    [[65, 65, GREEN, 'an element by <feImage>'], [45, 45, WHITE, 'and nothing beside it']]);

// The same filters on HTML, their space at the corner of the box.
add('<svg width="0" height="0" style="position:absolute"><filter id="h1" x="0" y="0" width="2" height="1"><feOffset dx="40"/></filter></svg>' +
    '<div style="width:40px;height:40px;background:green;filter:url(#h1)"></div>',
    [[20, 20, WHITE, 'an HTML box moved by its filter'], [60, 20, GREEN, 'to here']]);
add('<svg width="0" height="0" style="position:absolute"><filter id="h2" x="0" y="0" width="1" height="1"><feFlood flood-color="blue"/></filter></svg>' +
    '<div style="width:40px;height:40px;background:red;filter:url(#h2) invert(1)"></div>' +
    '<div style="width:40px;height:40px;background:green;filter:url(#nothing)"></div>',
    [[20, 20, [255, 255, 0], 'a list of filters on HTML'], [20, 60, GREEN, 'a reference to no filter on HTML']]);

const COLUMNS = 6;
document.body.style.margin = '0';
document.body.style.background = 'white';
document.body.innerHTML = cases.map((c, i) =>
    '<div style="position:absolute;left:' + (i % COLUMNS) * 100 + 'px;top:' + Math.floor(i / COLUMNS) * 100 +
    'px;width:100px;height:100px">' + c.html + '</div>').join('');
flush();

const wrong = () => {
    flush();
    const out = [];
    cases.forEach((c, i) => {
        for (const [x, y, want, what] of c.checks) {
            const got = getPixels((i % COLUMNS) * 100 + x, Math.floor(i / COLUMNS) * 100 + y, 1, 1).data;
            if (!near(got, want, 6)) out.push(what + ': ' + [got[0], got[1], got[2]] + ', not ' + want);
        }
    });
    return out;
};
waitUntil(() => wrong().length === 0);   // the pictures are decoded off the page thread
const left = wrong();
assert(left.length === 0, left.join('\n'));

// text-transform changes what is drawn and measured.
document.body.innerHTML = '<svg width="300" height="100"><text id="a" y="40" style="text-transform:uppercase">wide</text>' +
    '<text id="b" y="80">WIDE</text></svg>';
flush();
const a = document.getElementById('a').getComputedTextLength(), b = document.getElementById('b').getComputedTextLength();
assert(a > 0 && Math.abs(a - b) < 0.01, 'text-transform: ' + a + ' is not ' + b);

console.log('svg drawing: done');
