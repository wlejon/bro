// Rigid-body physics starter using bro.dynamics (Box3D) rendered on a 2D canvas.
// Full API reference: docs/dynamics-api.js

const canvas = document.getElementById('stage');
const ctx = canvas.getContext('2d');
const SCALE = 48; // pixels per meter

function resize() {
    canvas.width = window.innerWidth || 900;
    canvas.height = window.innerHeight || 600;
}
resize();
window.addEventListener('resize', resize);

const world = bro.dynamics.createWorld({ gravity: [0, -9.81, 0] });
const bodies = [];
const PALETTE = ['#e08e5a', '#63c7b2', '#7da6ff', '#e06c88', '#e5c07b'];

// Static floor and angled shelf (mass: 0 = fixed).
function addStaticBox(x, y, hx, hy, angleRad) {
    const hz = Math.sin(angleRad * 0.5);
    const hw = Math.cos(angleRad * 0.5);
    const id = world.addBox({
        position: [x, y, 0],
        rotation: [0, 0, hz, hw],
        half: [hx, hy, 0.5],
        mass: 0,
        friction: 0.6,
        restitution: 0.2,
    });
    bodies.push({ id, kind: 'box', hx, hy, color: '#2b3242', isStatic: true });
}

addStaticBox(0, -4.6, 12, 0.4, 0);
addStaticBox(-3.0, -1.2, 2.4, 0.2, -0.22);
addStaticBox(3.0, -2.4, 2.2, 0.2, 0.25);

function spawnBody(x, y, sphere) {
    const color = PALETTE[bodies.length % PALETTE.length];
    if (sphere) {
        const radius = 0.32 + (bodies.length % 3) * 0.08;
        const id = world.addSphere({
            position: [x, y, 0],
            radius,
            mass: 2.0,
            planar: true,
            friction: 0.4,
            restitution: 0.45,
        });
        bodies.push({ id, kind: 'sphere', r: radius, color });
    } else {
        const hx = 0.34 + (bodies.length % 3) * 0.07;
        const hy = 0.28 + (bodies.length % 2) * 0.1;
        const id = world.addBox({
            position: [x, y, 0],
            half: [hx, hy, 0.4],
            mass: 2.5,
            planar: true,
            friction: 0.5,
            restitution: 0.25,
        });
        bodies.push({ id, kind: 'box', hx, hy, color });
    }
}

// Seed a small initial stack so something moves right away.
for (let i = 0; i < 6; i++) {
    spawnBody(-2.6 + (i % 3) * 0.85, 1.5 + Math.floor(i / 3) * 0.9, i % 3 === 2);
}

canvas.addEventListener('pointerdown', (e) => {
    const x = (e.clientX - canvas.width * 0.5) / SCALE;
    const y = (canvas.height * 0.5 - e.clientY) / SCALE;
    spawnBody(x, y, e.shiftKey);
});

window.addEventListener('keydown', (e) => {
    if (e.code !== 'Space') return;
    for (const b of bodies) {
        if (!b.isStatic) world.applyImpulse(b.id, [(Math.random() - 0.5) * 4, 14, 0]);
    }
});

function draw() {
    world.step(1 / 60);

    ctx.fillStyle = '#14171f';
    ctx.fillRect(0, 0, canvas.width, canvas.height);

    ctx.save();
    ctx.translate(canvas.width * 0.5, canvas.height * 0.5);
    for (const b of bodies) {
        const p = world.pose(b.id); // [x, y, z, qx, qy, qz, qw]
        if (!p) continue;
        const angle = 2 * Math.atan2(p[5], p[6]);
        ctx.save();
        ctx.translate(p[0] * SCALE, -p[1] * SCALE);
        ctx.rotate(-angle);
        ctx.fillStyle = b.color;
        if (b.kind === 'sphere') {
            ctx.beginPath();
            ctx.arc(0, 0, b.r * SCALE, 0, Math.PI * 2);
            ctx.fill();
        } else {
            ctx.fillRect(-b.hx * SCALE, -b.hy * SCALE, b.hx * 2 * SCALE, b.hy * 2 * SCALE);
        }
        ctx.restore();
    }
    ctx.restore();
    requestAnimationFrame(draw);
}

requestAnimationFrame(draw);
