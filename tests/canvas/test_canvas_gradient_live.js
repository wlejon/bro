// A gradient is live: a stop added after it became the style is in the next
// draw. One with no stops, or no length, paints transparent black.
const c = document.createElement('canvas');
c.width = 100;
c.height = 20;
const g = c.getContext('2d');
const at = (x) => [...g.getImageData(x, 10, 1, 1).data];
const near = (got, want, what) =>
    assert(got.every((v, i) => Math.abs(v - want[i]) <= 4), `${what}: ${got}, not ${want}`);
const ramp = (...stops) => {
    const m = g.createLinearGradient(0, 0, 100, 0);
    stops.forEach(([o, colour]) => m.addColorStop(o, colour));
    return m;
};

let m = ramp();
g.fillStyle = m;
m.addColorStop(0, '#f00');
m.addColorStop(1, '#00f');
g.fillRect(0, 0, 100, 20);
near(at(50), [127, 0, 128, 255], 'stops added after it was the fill style');
m.addColorStop(0.5, '#0f0');
g.fillRect(0, 0, 100, 20);
near(at(50), [2, 252, 2, 255], 'and after it was drawn with');

g.clearRect(0, 0, 100, 20);
m = ramp();
g.strokeStyle = m;
g.lineWidth = 20;
g.save();
m.addColorStop(0, '#0f0');
g.strokeStyle = 'red';
g.restore();
g.beginPath();
g.moveTo(0, 10);
g.lineTo(100, 10);
g.stroke();
near(at(50), [0, 255, 0, 255], 'the stroke style, put back by restore()');

// Transparent black, whatever the colour before it was.
const fills = (style, what) => {
    g.globalCompositeOperation = 'source-over';
    g.fillStyle = 'red';
    g.fillRect(0, 0, 100, 20);
    g.fillStyle = style;
    g.fillRect(0, 0, 100, 20);
    near(at(50), [255, 0, 0, 255], `${what} paints nothing`);
    g.globalCompositeOperation = 'destination-in';
    g.fillRect(0, 0, 100, 20);
    near(at(50), [0, 0, 0, 0], `${what} keeps nothing in destination-in`);
    g.globalCompositeOperation = 'source-over';
};
fills(ramp(), 'one with no stops');
const point = g.createLinearGradient(50, 0, 50, 0);
point.addColorStop(0, '#0f0');
fills(point, 'one with no length');
const rings = g.createRadialGradient(50, 10, 5, 50, 10, 5);
rings.addColorStop(0, '#0f0');
fills(rings, 'one between two circles that are the same');

// Reported: a fade put on with destination-in.
g.fillStyle = 'red';
g.fillRect(0, 0, 100, 20);
m = ramp();
g.fillStyle = m;
m.addColorStop(0, '#000');
m.addColorStop(1, '#0000');
g.globalCompositeOperation = 'destination-in';
g.fillRect(0, 0, 100, 20);
assert(at(95)[3] < 20 && at(5)[3] > 230, `a fade: ${at(5)[3]} to ${at(95)[3]}`);
console.log('live gradients ok');
