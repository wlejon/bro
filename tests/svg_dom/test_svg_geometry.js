// getScreenCTM through CSS transforms, the boxes of shapes that are not drawn,
// and the svg that owns an element.

const near = (got, want, what) => assert(Math.abs(got - want) < 0.01, `${what}: ${got}, not ${want}`);
const matrix = (m, want, what) => ['a', 'b', 'c', 'd', 'e', 'f'].forEach((k, i) => near(m[k], want[i], `${what}, ${k}`));
const $ = (id) => document.getElementById(id);
const show = (html) => { document.body.innerHTML = html; flush(); };

// --- getScreenCTM -----------------------------------------------------------

show('<div id="box" style="position: absolute; left: 0; top: 0; width: 200px; height: 120px">'
    + '<svg id="s" width="200" height="120" style="display: block"><g transform="translate(5 6)"><rect id="r" x="10" y="10" width="20" height="20"/></g></svg></div>');
const ctm = (id, boxed, own) => {
    $('box').style.transform = boxed;
    $('s').style.transform = own;
    flush();
    return $(id).getScreenCTM();
};
matrix(ctm('s', '', ''), [1, 0, 0, 1, 0, 0], 'no transform');
matrix(ctm('s', 'translate(50px, 40px)', ''), [1, 0, 0, 1, 50, 40], 'an ancestor moved');
matrix(ctm('s', 'scale(2, 1)', ''), [2, 0, 0, 1, -100, 0], 'an ancestor scaled');
matrix(ctm('s', '', 'scale(0.5)'), [0.5, 0, 0, 0.5, 50, 30], 'itself scaled');
matrix(ctm('s', 'rotate(180deg)', 'translate(40px, 50px)'), [-1, 0, 0, -1, 160, 70], 'both');
matrix(ctm('r', 'scale(2, 1)', ''), [2, 0, 0, 1, -90, 6], 'a shape under them');

// A page point goes to the element's own space and back.
const p = new DOMPoint(0, 0).matrixTransform(ctm('r', 'translate(50px, 40px)', '').inverse());
near(p.x, -55, 'x');
near(p.y, -46, 'y');
assert(document.elementFromPoint(50 + 20, 40 + 20) === $('r'), 'the same shape is hit there');

// --- getBBox ----------------------------------------------------------------

const boxOf = (id, want) => {
    const b = $(id).getBBox();
    ['x', 'y', 'width', 'height'].forEach((k, i) => near(b[k], want[i], `${id}, ${k}`));
};
show('<svg width="400" height="300"><g id="g"><rect id="drawn" x="50" y="60" width="10" height="20"/>'
    + '<rect id="flat" x="5" y="6" width="10"/><rect id="less" x="5" y="6" width="-1" height="10"/>'
    + '<circle id="dot" cx="9" cy="9"/><ellipse id="thin" cx="9" cy="9" rx="4" ry="0"/></g>'
    + '<g id="lines"><line id="level" x1="10" y1="20" x2="90" y2="20"/><polyline id="up" points="30 5 30 45"/></g>'
    + '<defs><rect id="kept" x="1" y="2" width="3" height="4"/></defs></svg>');
for (const id of ['flat', 'less', 'dot', 'thin']) boxOf(id, [0, 0, 0, 0]);
boxOf('drawn', [50, 60, 10, 20]);
boxOf('g', [50, 60, 10, 20]);
boxOf('level', [10, 20, 80, 0]);
boxOf('lines', [10, 5, 80, 40]);
boxOf('kept', [1, 2, 3, 4]);

const partOf = (id, options, want, what) => {
    const b = $(id).getBBox(options);
    ['x', 'y', 'width', 'height'].forEach((k, i) =>
        assert(Math.abs(b[k] - want[i]) < 0.1, `${what}, ${k}: ${b[k]}, not ${want[i]}`));
};
show('<svg width="400" height="300"><marker id="m" markerWidth="4" markerHeight="4" refX="2" refY="2"><rect width="4" height="4"/></marker>'
    + '<clipPath id="k"><rect x="20" y="20" width="10" height="10"/></clipPath>'
    + '<rect id="r" x="10" y="10" width="40" height="20" stroke="red" stroke-width="4"/>'
    + '<path id="l" d="M100 50H150" stroke="red" stroke-width="2" marker-end="url(#m)"/>'
    + '<g id="g" transform="translate(5 5)"><rect x="10" y="10" width="40" height="40" clip-path="url(#k)"/></g></svg>');
partOf('r', {}, [10, 10, 40, 20], 'the fill');
partOf('r', { stroke: true }, [8, 8, 44, 24], 'with the stroke');
partOf('r', { fill: false }, [0, 0, 0, 0], 'nothing asked for');
partOf('l', { stroke: true }, [100, 49, 50, 2], 'a stroked line');
partOf('l', { markers: true }, [100, 46, 54, 8], 'its marker, twice as large as written');
partOf('g', { clipped: true }, [20, 20, 10, 10], 'what a clip path leaves');
partOf('g', {}, [10, 10, 40, 40], 'and all of it');

// --- ownerSVGElement --------------------------------------------------------

show('<svg id="outer"><g><svg id="inner"><rect id="deep"/></svg></g>'
    + '<foreignObject id="html"><div><svg id="again"><rect id="other"/></svg></div></foreignObject></svg>');
assert($('outer').ownerSVGElement === null, 'an outermost svg');
assert($('inner').ownerSVGElement === $('outer'), 'a nested svg');
assert($('deep').ownerSVGElement === $('inner'), 'the nearest');
assert($('html').ownerSVGElement === $('outer'), 'a foreignObject');
assert($('again').ownerSVGElement === null, 'an svg inside HTML');
assert($('other').ownerSVGElement === $('again'), 'and what is in it');
