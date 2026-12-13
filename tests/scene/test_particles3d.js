// Test scene.createParticles3D — the world-space 3D particle system.
// Exercises src/scene/nodes/particles3d_node.cpp, the particle pass in
// src/scene/vulkan/draw/pass_particles.cpp, and the Particles3D bindings in
// scene subsystem: emission + rendering into the 3D pass, the
// gravity arc against the analytic parabola, color-over-life in captured
// pixels, additive vs normal blend brightness, one-shot drain + onFinished
// (including deferred self-destroy), world-space trail vs local-space
// follow, immediate burst, the maxParticles cap, emit() overrides and pause,
// box emitter extents, soft particles under an ortho camera, and seeded
// determinism.
// All timing goes through advanceTime() virtual time; captures overshoot
// durations (+50 ms) because float dt sums can land epsilon-under a target.
// One 64 px scene throughout: each case destroys its emitters when done.
// Every advanceTime step renders the scene, so the cases that only count
// particles draw it at a quarter size.

function near(a, b, tol, label) {
    assert(Math.abs(a - b) < tol, `${label}: ${a} vs ${b}`);
}

// Mean of R,G,B over a pixel rect (uncovered pixels are RGBA(0,0,0,0)).
function regionBrightness(img, x0, y0, x1, y1) {
    let sum = 0, n = 0;
    for (let y = y0; y < y1; y++) {
        for (let x = x0; x < x1; x++) {
            const i = (y * img.width + x) * 4;
            sum += (img.data[i] + img.data[i + 1] + img.data[i + 2]) / 3;
            n++;
        }
    }
    return n ? sum / n : 0;
}

function avgBrightness(img) {
    return regionBrightness(img, 0, 0, img.width, img.height);
}

// Brightness-weighted row centroid — tracks where the particle cloud sits
// vertically on screen (row index grows downward).
function centroidY(img) {
    let sum = 0, wsum = 0;
    for (let y = 0; y < img.height; y++) {
        for (let x = 0; x < img.width; x++) {
            const i = (y * img.width + x) * 4;
            const b = (img.data[i] + img.data[i + 1] + img.data[i + 2]) / 3;
            sum += b;
            wsum += b * y;
        }
    }
    return sum > 0 ? wsum / sum : -1;
}

function channelSums(img) {
    let r = 0, g = 0, b = 0;
    for (let i = 0; i < img.data.length; i += 4) {
        r += img.data[i];
        g += img.data[i + 1];
        b += img.data[i + 2];
    }
    return { r, g, b };
}

const SIZE = 64;
const cv = document.createElement('canvas');
cv.setAttribute('width', String(SIZE));
cv.setAttribute('height', String(SIZE));
document.body.appendChild(cv);
flush();
const scene = cv.getContext('scene');

if (!scene) {
    missingGpuContext('scene');
} else {
    const camera = { fov: 60, near: 0.1, far: 100, position: [0, 0, 4], target: [0, 0, 0] };
    scene.setCamera(camera);
    scene.setToneMap({ mode: 'linear', gamma: 1.0 });
    // (Determinism compares two runs in one scene: nothing that gathers
    // over frames.)
    scene.setBounce(false);
    const capture = () => scene.captureFrame();
    // Cases that read counts, not pixels.
    const countsOnly = (on) => scene.setRenderScale(on ? 0.25 : 1);

    // ------------------------------------------------------------------
    // Burst is immediate; maxParticles caps; basic getters
    // ------------------------------------------------------------------
    {
        const em = scene.createParticles3D({
            name: 'caps', seed: 7, rate: 0, maxParticles: 50, lifetime: 5,
            velocity: { speed: 0 },
        });
        assert(em.type === 'particles3d', 'node type is particles3d');
        assert(em.particleCount === 0, 'starts empty');
        em.burst(30);
        assert(em.particleCount === 30, `burst(30) spawns immediately (${em.particleCount})`);
        em.burst(500);
        assert(em.particleCount === 50, `maxParticles caps the pool (${em.particleCount})`);
        assert(em.liveCount === 50, 'liveCount alias matches');
        assert(em.isPlaying === true, 'playing by default');
        em.clear();
        assert(em.particleCount === 0, 'clear() kills all live particles');
        em.destroy();
    }

    // ------------------------------------------------------------------
    // Emitted particles appear in the expected screen region
    // ------------------------------------------------------------------
    {
        const em = scene.createParticles3D({
            seed: 11, rate: 0, burst: 100, maxParticles: 200,
            lifetime: 5, velocity: { speed: 0 },
            size: { start: 0.5, end: 0.5 },
            color: { start: '#ffffff', end: '#ffffff' },
        });
        advanceTime(66);
        const img = capture();
        assert(img !== null, 'captureFrame returns pixels');
        const t = Math.floor(SIZE / 3);
        const center = regionBrightness(img, t, t, 2 * t, 2 * t);
        const corner = regionBrightness(img, 0, 0, SIZE / 8, SIZE / 8);
        assert(center > 8, `particles light up the screen center (${center})`);
        assert(corner < 2, `corners stay empty (${corner})`);
        em.destroy();
    }

    // ------------------------------------------------------------------
    // Gravity arc: cloud centroid falls following y(t) = -g t^2 / 2
    // ------------------------------------------------------------------
    {
        const em = scene.createParticles3D({
            seed: 3, rate: 0, burst: 150, maxParticles: 200,
            lifetime: 10, velocity: { speed: 0 },
            gravity: [0, -5, 0],
            size: { start: 0.3, end: 0.3 },
            color: { start: '#ffffff', end: '#ffffff' },
        });
        // Screen-space prediction: camera at z=4 looking at origin, fov 60
        // => half-height at the z=0 plane is tan(30) * 4 ~ 2.309 world units
        // mapping to SIZE/2 pixels.
        const worldToPx = (SIZE / 2) / (Math.tan(Math.PI / 6) * 4);
        const rowFor = (y) => SIZE / 2 - y * worldToPx;

        advanceTime(216);                        // ~0.2 s
        const cA = centroidY(capture());
        advanceTime(600);                        // ~0.8 s total
        const cB = centroidY(capture());

        assert(cA >= 0 && cB >= 0, 'both captures contain particles');
        assert(cB > cA + SIZE / 12, `cloud fell between captures (${cA} -> ${cB})`);
        // Analytic check with a tolerant band (the exact virtual time is a
        // multiple of 16 ms, and the soft-point falloff blurs the centroid).
        const yA = -0.5 * 5 * 0.216 * 0.216;
        const yB = -0.5 * 5 * 0.816 * 0.816;
        near(cA, rowFor(yA), SIZE / 10, 'early centroid near analytic parabola');
        near(cB, rowFor(yB), SIZE / 8, 'late centroid near analytic parabola');
        em.destroy();
    }

    // ------------------------------------------------------------------
    // Color-over-life shifts the captured hue red -> blue
    // ------------------------------------------------------------------
    {
        const em = scene.createParticles3D({
            seed: 5, rate: 0, burst: 100, maxParticles: 200,
            lifetime: 1.0, velocity: { speed: 0 },
            size: { start: 0.6, end: 0.6 },
            color: { start: '#ff0000', end: '#0000ff' },
        });
        // The lerp runs in linear space, so the "off" channel keeps a small
        // sRGB-visible tail near the ends — assert dominance, not purity.
        advanceTime(66);                          // u ~ 0.07: red end
        const early = channelSums(capture());
        assert(early.r > early.b * 2, `early frame is red-dominant (r=${early.r} b=${early.b})`);
        advanceTime(850);                         // u ~ 0.92: blue end
        const late = channelSums(capture());
        assert(late.b > late.r * 2, `late frame is blue-dominant (r=${late.r} b=${late.b})`);
        assert(late.r < early.r && late.b > early.b, 'hue crossfades over life');
        em.destroy();
    }

    // ------------------------------------------------------------------
    // Additive blend stacks brighter than normal blend
    // ------------------------------------------------------------------
    {
        const opts = {
            seed: 9, rate: 0, burst: 120, maxParticles: 200,
            lifetime: 5, velocity: { speed: 0 },
            size: { start: 0.5, end: 0.5 },
            color: { start: '#606060', end: '#606060' },
        };
        const brightness = (blend) => {
            const em = scene.createParticles3D(Object.assign({ blend }, opts));
            advanceTime(33);
            const b = avgBrightness(capture());
            em.destroy();
            return b;
        };
        const normal = brightness('normal'), additive = brightness('additive');
        assert(additive > normal * 1.5, `additive stacks brighter than normal (${additive} vs ${normal})`);
    }

    // ------------------------------------------------------------------
    // World space leaves a trail behind a moving emitter; local follows it
    // ------------------------------------------------------------------
    {
        const common = {
            rate: 400, maxParticles: 600, lifetime: 5,
            velocity: { speed: 0 }, size: { start: 0.3, end: 0.3 },
            color: { start: '#ffffff', end: '#ffffff' },
        };
        const mid = SIZE / 2;
        const halves = (space) => {
            const em = scene.createParticles3D(Object.assign({ seed: 21, space, position: [-1.5, 0, 0] }, common));
            advanceTime(300);
            em.position = [1.5, 0, 0];
            advanceTime(300);
            const img = capture();
            em.destroy();
            return [regionBrightness(img, 0, 0, mid, SIZE), regionBrightness(img, mid, 0, SIZE, SIZE)];
        };
        // Absolute levels are small — a saturated disc averaged over a half
        // of the frame — so assert presence, not intensity.
        const [wLeft, wRight] = halves('world');
        assert(wLeft > 0.5, `world space: trail persists at the old position (${wLeft})`);
        assert(wRight > 0.5, `world space: new particles at the new position (${wRight})`);
        const [lLeft, lRight] = halves('local');
        console.log(`trail: world ${wLeft.toFixed(2)} | ${wRight.toFixed(2)}, local ${lLeft.toFixed(2)} | ${lRight.toFixed(2)}`);
        assert(lRight > 0.5, `local space: cloud renders at the node (${lRight})`);
        assert(lLeft < lRight * 0.05, `local space: whole cloud rides the node, no trail (${lLeft} vs ${lRight})`);
    }

    // ------------------------------------------------------------------
    // Determinism: same seed + same dt steps => identical pixels
    // ------------------------------------------------------------------
    {
        const runOnce = () => {
            const em = scene.createParticles3D({
                seed: 1234, shape: { type: 'sphere', radius: 0.6 },
                rate: 150, burst: 40, maxParticles: 400,
                lifetime: { min: 0.5, max: 2.0 },
                velocity: { speed: 1.2, speedSpread: 0.8, spread: 45 },
                gravity: [0, -2, 0], drag: 0.7,
                size: { start: 0.25, end: 0.05 },
                color: { start: '#ffcc88', end: '#3355ff' },
                rotation: { start: 0, spinSpeed: 90, spinSpread: 180 },
            });
            advanceTime(500);
            const img = capture();
            em.destroy();
            return img;
        };
        const a = runOnce();
        const b = runOnce();
        assert(a.data.length === b.data.length, 'capture sizes match');
        let diff = 0;
        for (let i = 0; i < a.data.length; i++) {
            if (a.data[i] !== b.data[i]) diff++;
        }
        assert(avgBrightness(a) > 1, 'deterministic scene actually rendered particles');
        assert(diff === 0, `same seed + same steps reproduce exactly (${diff} bytes differ)`);
    }

    // ------------------------------------------------------------------
    // emit(): per-call position, size and tint on a pooled system; paused
    // freezes ages until resumed
    // ------------------------------------------------------------------
    {
        const em = scene.createParticles3D({
            seed: 5, rate: 0, maxParticles: 200, lifetime: 0.4,
            velocity: { speed: 0 }, blend: 'additive',
            size: { start: 0.3, end: 0.3 },
            color: { start: '#ffffff', end: '#ffffff' },
        });
        em.emit({ count: 20, position: [-1.2, 0, 0], speed: 0, sizeScale: 1, tint: [1, 0, 0, 1] });
        em.emit(new Float64Array([20, 1.2, 0, 0, 0, 1, 0, 0, 0, 0, 3, 1, 0, 0, 1, 1]));
        assert(em.particleCount === 40, `emit adds immediately (${em.particleCount})`);
        advanceTime(33);
        const img = capture();
        const half = SIZE / 2;
        const left = channelSums({ data: img.data.filter((_, i) => ((i >> 2) % SIZE) < half) });
        const right = channelSums({ data: img.data.filter((_, i) => ((i >> 2) % SIZE) >= half) });
        assert(left.r > left.b * 4, `left burst tinted red (${JSON.stringify(left)})`);
        assert(right.b > right.r * 4, `right burst tinted blue (${JSON.stringify(right)})`);
        assert(right.b > left.r * 2, `sizeScale 3 covers more pixels (${right.b} vs ${left.r})`);
        countsOnly(true);
        em.paused = true;
        assert(em.paused === true, 'paused reads back');
        advanceTime(600);
        assert(em.particleCount === 40, `paused particles hold (${em.particleCount})`);
        em.paused = false;
        advanceTime(500);
        assert(em.particleCount === 0, `resumed particles expire (${em.particleCount})`);
        em.emit({ count: 5, position: [0, 0, 0], speed: 0, lifeScale: 4 });
        advanceTime(600);
        assert(em.particleCount === 5, `lifeScale stretches the lifetime (${em.particleCount})`);
        em.destroy();
    }

    // ------------------------------------------------------------------
    // One-shot: emits for `duration`, drains, fires onFinished exactly once
    // ------------------------------------------------------------------
    {
        let finishes = 0;
        const em = scene.createParticles3D({
            seed: 13, rate: 200, duration: 0.25, lifetime: 0.15,
            maxParticles: 200, velocity: { speed: 0.5, spread: 180 },
            onFinished: () => finishes++,
        });
        advanceTime(100);
        assert(em.particleCount > 0, 'one-shot emits during its window');
        assert(finishes === 0, 'onFinished not fired while alive');
        advanceTime(500);                         // window 250 + life 150 + slack
        assert(em.particleCount === 0, `one-shot drained (${em.particleCount})`);
        assert(finishes === 1, `onFinished fired exactly once (${finishes})`);
        assert(em.isPlaying === false, 'one-shot deactivates after finishing');
        advanceTime(100);
        assert(finishes === 1, 'onFinished does not re-fire');

        // play() restarts the window and re-arms onFinished.
        em.play();
        assert(em.isPlaying === true, 'play() restarts a finished one-shot');
        advanceTime(500);
        assert(finishes === 2, `restart fires onFinished again (${finishes})`);
        em.destroy();
    }

    // ------------------------------------------------------------------
    // Deferred destroy: onFinished may destroy its own emitter node
    // ------------------------------------------------------------------
    {
        let finishes = 0;
        const em = scene.createParticles3D({
            name: 'selfdestruct',
            seed: 17, rate: 100, duration: 0.1, lifetime: 0.1, maxParticles: 64,
        });
        em.onFinished = () => { finishes++; em.destroy(); };
        // A bystander system keeps ticking through the destroy.
        const other = scene.createParticles3D({ seed: 1, rate: 50, lifetime: 0.5 });
        advanceTime(400);
        assert(finishes === 1, `self-destroying onFinished ran once (${finishes})`);
        assert(scene.findByName('selfdestruct') === null, 'node destroyed from its own callback');
        assert(other.particleCount > 0, 'other systems keep simulating');
        advanceTime(100);                         // no crash after the destroy
        other.destroy();
    }

    // ------------------------------------------------------------------
    // stop() halts emission but live particles finish; rate setter works
    // ------------------------------------------------------------------
    {
        const em = scene.createParticles3D({
            seed: 2, rate: 100, lifetime: 0.3, maxParticles: 200,
        });
        advanceTime(100);
        assert(em.particleCount > 0, 'rate emission produced particles');
        assert(Math.abs(em.rate - 100) < 1e-6, 'rate getter round-trips');
        em.stop();
        assert(em.isPlaying === false, 'stop() halts emission');
        advanceTime(400);                         // life 0.3 + slack
        assert(em.particleCount === 0, 'existing particles drain after stop()');
        em.rate = 50;
        assert(Math.abs(em.rate - 50) < 1e-6, 'rate setter works');
        em.destroy();
    }
    countsOnly(false);

    // ------------------------------------------------------------------
    // A box emitter's halfExtents: a wide flat box spawns across the view in
    // a thin band; the default box (0.5 each way) leaves the sides empty.
    // ------------------------------------------------------------------
    {
        const sides = (opts) => {
            const em = scene.createParticles3D({
                seed: 7, burst: 400, maxParticles: 400, lifetime: 10, autoplay: false,
                velocity: { speed: 0 }, size: 0.08, color: '#ffffff', blend: 'additive', ...opts,
            });
            advanceTime(16);
            const img = capture();
            em.destroy();
            // The outer strips of the frame (x in [2, 10) of 64 and its mirror):
            // world x beyond about ±1.6 at z = 0.
            const e = SIZE / 32, w = SIZE * 5 / 32;
            const side = regionBrightness(img, e, 0, w, SIZE) + regionBrightness(img, SIZE - w, 0, SIZE - e, SIZE);
            const top = regionBrightness(img, 0, 0, SIZE, Math.round(SIZE * 30 / 128));
            return { side, top };
        };
        const wide = sides({ shape: { type: 'box', halfExtents: [2.2, 0.05, 0.05] } });
        const plain = sides({ shape: { type: 'box' } });
        const cube = sides({ shape: { type: 'box', radius: 2.2 } });
        console.log(`box emitters: wide ${JSON.stringify(wide)}, default ${JSON.stringify(plain)}, cube ${JSON.stringify(cube)}`);
        assert(wide.side > 2, `a wide box reaches the sides (${wide.side})`);
        assert(wide.top < 0.5, `a flat box stays in its band (${wide.top})`);
        assert(plain.side < 0.5, `the default box does not reach the sides (${plain.side})`);
        assert(cube.side > 2 && cube.top > 1, `a box's radius makes it a cube (${cube.side}, ${cube.top})`);
    }

    // ------------------------------------------------------------------
    // Soft particles under an orthographic camera: a quad just in front of a
    // wall fades, one far in front of it does not.
    // ------------------------------------------------------------------
    {
        scene.setCamera({ mode: 'orthographic', size: 4, near: 0.1, far: 50, eye: [0, 0, 10], target: [0, 0, 0] });
        scene.setAmbient({ color: [0, 0, 0] });
        const wall = scene.createMesh({ mesh: Mesh.box(10, 10, 0.1), z: -0.1, color: [0, 0, 0, 1], roughness: 1 });
        const em = scene.createParticles3D({
            seed: 3, rate: 0, burst: 1, maxParticles: 1, lifetime: 10,
            velocity: { speed: 0 }, size: { start: 2, end: 2 }, blend: 'additive',
            color: { start: '#ffffff', end: '#ffffff' }, softness: 0,
        });
        advanceTime(16);
        const t = SIZE / 2;
        const middle = () => regionBrightness(capture(), t - 2, t - 2, t + 2, t + 2);
        const hard = middle();
        em.softness = 2;
        const nearWall = middle();
        wall.z = -5;
        const far = middle();
        assert(hard > 100, `the hard particle draws over the wall (${hard})`);
        assert(nearWall < hard * 0.2, `ortho: a soft particle 0.1 from the wall fades (${nearWall} vs ${hard})`);
        assert(far > hard * 0.9, `ortho: a soft particle 5 from the wall stays (${far} vs ${hard})`);
    }

    console.log('particles3d tests passed');
}
