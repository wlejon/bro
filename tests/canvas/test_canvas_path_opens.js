// "Ensure there is a subpath" (HTML, Building paths): a path begun by a line
// or a curve starts where that one says, not at the canvas's corner.
const canvas = document.createElement('canvas');
canvas.width = canvas.height = 60;
const ctx = canvas.getContext('2d');
const filled = (x, y) => ctx.getImageData(x, y, 1, 1).data[3] > 127;

const SHAPES = {
    lineTo(p) { p.lineTo(40, 30); p.lineTo(55, 30); p.lineTo(55, 50); p.lineTo(40, 50); },
    quadraticCurveTo(p) { p.quadraticCurveTo(40, 30, 55, 30); p.lineTo(55, 50); p.lineTo(40, 50); },
    bezierCurveTo(p) { p.bezierCurveTo(40, 30, 50, 30, 55, 30); p.lineTo(55, 50); p.lineTo(40, 50); },
    arcTo(p) { p.arcTo(40, 30, 55, 30, 5); p.lineTo(55, 30); p.lineTo(55, 50); p.lineTo(40, 50); },
};
for (const [name, draw] of Object.entries(SHAPES)) {
    for (const own of [false, true]) {
        ctx.clearRect(0, 0, 60, 60);
        if (own) { const p = new Path2D(); draw(p); ctx.fill(p); } else { ctx.beginPath(); draw(ctx); ctx.fill(); }
        const how = own ? 'Path2D' : 'context';
        assert(filled(48, 40), `${name} first on a ${how}: its shape is filled`);
        assert(!filled(20, 18) && !filled(30, 25), `${name} first on a ${how}: nothing is drawn from the corner`);
    }
}
