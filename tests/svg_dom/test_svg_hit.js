// What of an <svg> is under a point: text, groups, uses, clips, strokes, and the
// HTML in a <foreignObject>.

document.body.style.margin = '0';
const at = (x, y) => {
    const el = document.elementFromPoint(x, y);
    return el ? el.id || el.localName : 'nothing';
};
const is = (x, y, want, what) => assert(at(x, y) === want, `${what}: ${at(x, y)} at ${x},${y}, not ${want}`);
const show = (inner) => {
    document.body.innerHTML = `<svg id="s" width="400" height="300" style="display: block">${inner}</svg>`;
    flush();
};

// Text, by its characters' cells
show('<text id="t" x="20" y="60" font-size="40">MM<tspan id="b" fill="red">MM</tspan></text>');
is(30, 50, 't', 'text');
const cell = document.getElementById('b').getExtentOfChar(0);
is(cell.x + 5, 50, 'b', 'a tspan');
is(30, 100, 's', 'below it');
show('<text id="t" x="20" y="60" font-size="40" pointer-events="none">MM</text>');
is(30, 50, 's', 'text that takes none');
show('<text id="t" x="0" y="0" font-size="40" transform="translate(100 100) rotate(90)">MMMM</text>');
is(110, 160, 't', 'text that is turned');
is(170, 90, 's', 'where it would be');

// Groups
show('<g id="g" transform="translate(50 0)"><rect id="a" width="20" height="20"/><rect id="c" x="80" width="20" height="20"/></g>');
is(55, 5, 'a', 'in a group');
is(100, 5, 's', 'between the two');
show('<g id="g" pointer-events="bounding-box"><rect id="a" width="20" height="20" pointer-events="none"/><rect id="c" x="80" width="20" height="20"/></g>');
is(50, 5, 'g', "a group's bounding box");
is(85, 5, 'c', 'a shape before it');

// Uses
show('<defs><symbol id="y" viewBox="0 0 10 10"><circle cx="5" cy="5" r="5"/></symbol></defs><use id="u" href="#y" x="100" y="100" width="40" height="40"/>');
is(120, 120, 'u', 'a use');
is(102, 102, 's', 'its corner, where the circle is not');

// Clip paths
show('<clipPath id="k"><circle cx="50" cy="50" r="20"/></clipPath><rect id="a" width="100" height="100" clip-path="url(#k)"/>');
is(50, 50, 'a', 'within the clip');
is(10, 10, 's', 'outside it');
show('<rect id="a" width="100" height="100" style="clip-path: circle(20px at 50px 50px)"/>');
is(50, 50, 'a', 'within a shape');
is(10, 10, 's', 'outside a shape');

// Strokes
show('<path id="p" d="M50 50H150" stroke="black" stroke-width="20" stroke-linecap="square"/>');
is(45, 50, 'p', 'a square cap');
is(35, 50, 's', 'past it');
show('<g transform="scale(10)"><path id="p" d="M5 5H15" stroke="black" stroke-width="4" vector-effect="non-scaling-stroke"/></g>');
is(100, 51, 'p', 'a stroke that does not scale');
is(100, 60, 's', 'no wider');

// HTML
show('<foreignObject id="f" x="50" y="50" width="200" height="100"><div xmlns="http://www.w3.org/1999/xhtml" style="padding: 10px"><button id="h" style="display: block; width: 80px; height: 30px">Go</button></div></foreignObject>');
is(100, 75, 'h', 'a button in a foreignObject');
is(10, 10, 's', 'beside it');

// As many elements as there are
const many = [];
for (let i = 0; i < 20000; i++) many.push(`<rect x="${i % 200}" y="${Math.floor(i / 200)}" width="1" height="1"/>`);
show(many.join('') + '<rect id="last" x="300" y="200" width="50" height="50"/>');
is(320, 220, 'last', 'the 20,001st');
const box = document.getElementById('s').getBBox();
assert(box.x + box.width === 350, `all of them in the box: ${box.width}`);
