// createConicGradient(startAngle, x, y): the stops go clockwise about a point,
// from the start angle, once round.
const canvas = document.createElement('canvas');
canvas.width = canvas.height = 100;
const ctx = canvas.getContext('2d');

function fill(start) {
    const g = ctx.createConicGradient(start, 50, 50);
    assert(g instanceof CanvasGradient, 'a CanvasGradient');
    // Four quarters, each of one colour.
    ['#f00', '#0f0', '#00f', '#ff0'].forEach((c, i) => {
        g.addColorStop(i / 4, c);
        g.addColorStop((i + 1) / 4, c);
    });
    ctx.fillStyle = g;
    ctx.fillRect(0, 0, 100, 100);
    // Below right, below left, above left, above right.
    return [[80, 80], [20, 80], [20, 20], [80, 20]].map(([x, y]) => {
        const [r, gr, b] = ctx.getImageData(x, y, 1, 1).data;
        return (r > 127 ? 'r' : '') + (gr > 127 ? 'g' : '') + (b > 127 ? 'b' : '');
    }).join(' ');
}
function same(got, want, what) {
    assert(got === want, `${what}: ${got}, expected ${want}`);
}

same(fill(0), 'r g b rg', 'from the right, clockwise');
same(fill(Math.PI / 2), 'rg r g b', 'from below');
same(fill(-Math.PI / 2), 'g b rg r', 'from above');
same(fill(Math.PI * 4), 'r g b rg', 'whole turns change nothing');

for (const args of [[NaN, 0, 0], [0, Infinity, 0], [0, 0, -Infinity], [0, 0]]) {
    let name = '';
    try { ctx.createConicGradient(...args); } catch (e) { name = e.name; }
    same(name, 'TypeError', `createConicGradient(${args})`);
}
