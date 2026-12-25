// The operators that change what lies outside the shape do so over the whole
// canvas, or the whole of the clip; the others leave it alone.

const S = 100;
function drawn(op, draw, clip) {
    const c = document.createElement('canvas');
    c.width = c.height = S;
    const g = c.getContext('2d');
    g.fillStyle = '#f00';
    g.fillRect(0, 0, S, S);
    if (clip) { g.beginPath(); g.rect(...clip); g.clip(); }
    g.globalCompositeOperation = op;
    g.fillStyle = g.strokeStyle = '#00f';
    draw(g);
    return (x, y) => Array.from(g.getImageData(x, y, 1, 1).data).join();
}
const stamp = document.createElement('canvas');
stamp.width = stamp.height = 40;
{ const g = stamp.getContext('2d'); g.fillStyle = '#00f'; g.fillRect(0, 0, 40, 40); }
const ways = {
    fillRect: (g) => g.fillRect(30, 30, 40, 40),
    fill: (g) => { g.beginPath(); g.rect(30, 30, 40, 40); g.fill(); },
    stroke: (g) => { g.lineWidth = 40; g.beginPath(); g.moveTo(30, 50); g.lineTo(70, 50); g.stroke(); },
    drawImage: (g) => g.drawImage(stamp, 30, 30),
    fillText: (g) => { g.font = '60px sans-serif'; g.textAlign = 'center'; g.textBaseline = 'middle'; g.fillText('\u2588', 50, 50); },
};
const RED = '255,0,0,255', BLUE = '0,0,255,255', NONE = '0,0,0,0';
// What is at the middle of the shape, and well outside it, over a red canvas.
const want = {
    'source-over': [BLUE, RED], 'source-atop': [BLUE, RED], 'destination-over': [RED, RED], 'destination-out': [NONE, RED], xor: [NONE, RED],
    'source-in': [BLUE, NONE], 'source-out': [NONE, NONE], 'destination-in': [RED, NONE], 'destination-atop': [RED, NONE], copy: [BLUE, NONE],
};
for (const op in want) for (const way in ways) {
    const at = drawn(op, ways[way]), [inside, outside] = want[op];
    assert(at(50, 50) === inside, `${op} by ${way}, inside: ${at(50, 50)}, not ${inside}`);
    assert(at(5, 5) === outside, `${op} by ${way}, outside: ${at(5, 5)}, not ${outside}`);
    const cut = drawn(op, ways[way], [20, 20, 60, 60]);
    assert(cut(5, 5) === RED, `${op} by ${way}, outside the clip: ${cut(5, 5)}`);
    assert(cut(22, 22) === outside, `${op} by ${way}, in the clip and outside the shape: ${cut(22, 22)}, not ${outside}`);
}
// On the page, where nothing is read back: as it is shown.
document.body.style.cssText = 'margin: 0; background: #0f0';
const ops = Object.keys(want);
ops.forEach((op, k) => {
    const c = document.createElement('canvas');
    c.width = c.height = S;
    c.style.cssText = `position: absolute; top: 0; left: ${k * S}px`;
    document.body.append(c);
    const g = c.getContext('2d');
    g.fillStyle = '#f00';
    g.fillRect(0, 0, S, S);
    g.globalCompositeOperation = op;
    g.fillStyle = '#00f';
    ways.fill(g);
});
flush();
const seen = (rgba) => (rgba === NONE ? '0,255,0' : rgba.slice(0, -4));
const near = (x, y) => { const p = getPixel(x, y); return [p.r, p.g, p.b].join(); };
ops.forEach((op, k) => want[op].forEach((rgba, i) => {
    const [x, y] = i ? [5, 5] : [50, 50];
    assert(near(k * S + x, y) === seen(rgba), `${op} on the page, ${i ? 'outside' : 'inside'}: ${near(k * S + x, y)}, not ${seen(rgba)}`);
}));
console.log('composite over the whole canvas: ok');
