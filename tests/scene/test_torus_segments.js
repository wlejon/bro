// A torus takes `segments` for its count around, as a sphere and a cylinder
// do (majorSegments still names it). A thin ring 10 m across: rays straight
// down onto the circle at 9.97 m hit it all the way round at 96 segments; at
// the default 24, each facet's chord runs 8.6 cm inside the circle at its
// middle, past the tube's 5 cm, so rays there miss.
const canvas = document.createElement('canvas');
canvas.setAttribute('width', '120');
canvas.setAttribute('height', '80');
document.body.appendChild(canvas);
const scene = canvas.getContext('scene');

function hitsAround(opts) {
    const ring = scene.createMesh({ mesh: 'torus', majorRadius: 10, minorRadius: 0.05, ...opts });
    let hits = 0;
    const n = 240;
    for (let i = 0; i < n; i++) {
        const a = (i / n) * Math.PI * 2;
        const hit = scene.raycast([9.97 * Math.cos(a), 5, 9.97 * Math.sin(a)], [0, -1, 0], 20);
        if (hit && hit.node === ring) hits++;
    }
    ring.destroy();
    return { hits, n };
}

const fine = hitsAround({ segments: 96 });
const named = hitsAround({ majorSegments: 96 });
const coarse = hitsAround({});
console.log(`segments 96: ${fine.hits}/${fine.n}; majorSegments 96: ${named.hits}/${named.n}; default: ${coarse.hits}/${coarse.n}`);
assert(fine.hits === fine.n, `segments: 96 rounds the ring (${fine.hits}/${fine.n})`);
assert(named.hits === named.n, `majorSegments: 96 rounds the ring (${named.hits}/${named.n})`);
assert(coarse.hits < coarse.n * 0.9, `the default 24 is faceted (${coarse.hits}/${coarse.n})`);
