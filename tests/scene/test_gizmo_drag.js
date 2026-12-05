// bro.gizmo — drag math under scaled and orthographic views.
//
// Two independent bugs made the gizmo hard to use in exactly the views an
// editor spends its time in:
//
//   1. Mouse routing fed unprojectLocal() an offset measured in absolute
//      (post-CSS-transform) screen pixels, while unprojectLocal divides by the
//      canvas's *layout* size. Under a scale(2) the normalized device x ran
//      -1..3 instead of -1..1, so the ray missed: handles could not even be
//      picked, never mind dragged predictably.
//
//   2. screenStableScale() computed world-units-per-pixel as
//      distance * tan(fov/2), which is a perspective identity. Under an
//      orthographic camera that quantity is fixed by the projection's
//      half-height and does not involve distance at all, so dollying an ortho
//      camera — a no-op on screen — scaled the gizmo with it, and zooming
//      (which changes the half-height) failed to resize it. Every pick radius
//      multiplies by that scale, so grab regions swelled until neighbouring
//      axes overlapped and a drag caught the wrong one.
//
// Both are measured through the real input path (mouseDown/mouseMove) rather
// than by calling the math directly, so routing and picking stay covered.

function makeCanvas(cssScale) {
    document.body.innerHTML = '';
    flush();
    const c = document.createElement('canvas');
    c.setAttribute('width', '400');
    c.setAttribute('height', '300');
    c.style.position = 'absolute';
    c.style.left = '0px';
    c.style.top = '0px';
    c.style.width = '400px';
    c.style.height = '300px';
    if (cssScale !== 1) {
        c.style.transform = 'scale(' + cssScale + ')';
        c.style.transformOrigin = '0 0';
    }
    document.body.appendChild(c);
    flush();
    return c;
}

// The canvas's scene, without the bounce light: what is tested is picking
// and drag math, not the picture, and on Lavapipe the bounce's gather made
// this test's many frames over six times slower.
function sceneOf(c) {
    const s = c.getContext('scene');
    s?.setBounce(false);
    return s;
}

// Attach a recording target and return it. Deltas accumulate so a test can
// compare total world movement for a gesture.
function attachTarget() {
    const sel = { x: 0, y: 0, z: 0, grabbed: false };
    bro.gizmo.attach({
        position: () => [sel.x, sel.y, sel.z],
        orientation: () => [0, 0, 0, 1],
        beginDrag: () => { sel.grabbed = true; },
        translate: (dx, dy, dz) => { sel.x += dx; sel.y += dy; sel.z += dz; },
        rotate: () => {},
        scale: () => {},
        endDrag: () => {},
    });
    flush();
    return sel;
}

// ===========================================================================
// A CSS transform on the canvas must not change what a drag does.
//
// The gesture is expressed in CANVAS coordinates and multiplied into screen
// space by the scale, so both runs are the same gesture as far as the scene
// is concerned and must produce the same world-space delta.
// ===========================================================================
function dragAlongX(cssScale) {
    const c = makeCanvas(cssScale);
    const s = sceneOf(c);
    if (!s) return null;
    s.setCamera({ fov: 60, near: 0.1, far: 100,
                  position: [0, 0, 8], target: [0, 0, 0], up: [0, 1, 0] });
    flush();
    bro.gizmo.setMode('translate');
    const sel = attachTarget();

    const y = 150 * cssScale;
    mouseMove(240 * cssScale, y);
    mouseDown(240 * cssScale, y);
    mouseMove(280 * cssScale, y);
    mouseUp(280 * cssScale, y);
    flush();
    return sel;
}

const plain = dragAlongX(1);
if (!plain) {
    missingGpuContext('scene');
} else {
    assert(plain.grabbed, 'the +X handle was grabbed in an unscaled view');
    assert(plain.x > 0.1, 'the unscaled drag moved the target, dx=' + plain.x);

    for (const scale of [2, 0.5, 1.75]) {
        const scaled = dragAlongX(scale);
        assert(scaled.grabbed,
               'the +X handle was grabbed under CSS scale(' + scale + ')');
        // Same gesture in canvas space => same world delta, transform aside.
        const drift = Math.abs(scaled.x - plain.x);
        assert(drift < 1e-3,
               'CSS scale(' + scale + ') left the drag unchanged: expected dx=' +
               plain.x + ', got ' + scaled.x);
    }

    // =======================================================================
    // Screen-stable size: the gizmo occupies the same number of screen pixels
    // regardless of camera distance, ortho zoom, or projection mode.
    //
    // Measured by walking right from the pivot and recording the last pixel
    // that still hovers the +X handle — i.e. the handle's on-screen extent.
    // =======================================================================
    function handleExtent(camera) {
        const c = makeCanvas(1);
        const s = sceneOf(c);
        if (!s) return -1;
        s.setCamera(camera);
        flush();
        bro.gizmo.setMode('translate');
        attachTarget();

        let last = -1;
        for (let px = 200; px < 399; px++) {
            mouseMove(px, 150);
            if (bro.gizmo.hovered === 'x') last = px;
        }
        return last < 0 ? -1 : last - 200;
    }

    const ortho = (dist, size) => ({
        mode: 'orthographic', size: size, near: 0.1, far: 1000,
        position: [0, 0, dist], target: [0, 0, 0], up: [0, 1, 0],
    });
    const persp = (dist) => ({
        fov: 60, near: 0.1, far: 1000,
        position: [0, 0, dist], target: [0, 0, 0], up: [0, 1, 0],
    });

    // Dollying an orthographic camera changes nothing on screen, so it must
    // not change the gizmo's size. This is what regressed: the extent scaled
    // linearly with distance until it swallowed the viewport.
    const o1 = handleExtent(ortho(1, 10));
    assert(o1 > 0, 'the +X handle is pickable under an ortho camera');
    for (const dist of [2, 3, 8, 40]) {
        const oN = handleExtent(ortho(dist, 10));
        assert(Math.abs(oN - o1) <= 2,
               'ortho gizmo size is independent of camera distance: dist=1 gave ' +
               o1 + 'px, dist=' + dist + ' gave ' + oN + 'px');
    }

    // Zooming an ortho camera (changing `size`) must likewise keep it stable.
    for (const size of [2, 5, 20, 50]) {
        const oz = handleExtent(ortho(5, size));
        assert(Math.abs(oz - o1) <= 2,
               'ortho gizmo size is independent of zoom: size=10 gave ' + o1 +
               'px, size=' + size + ' gave ' + oz + 'px');
    }

    // Perspective was already stable; assert it stayed that way, and that the
    // two projection modes agree — they are both targeting the same pixel size.
    const p1 = handleExtent(persp(5));
    const p2 = handleExtent(persp(15));
    assert(Math.abs(p2 - p1) <= 2,
           'perspective gizmo size is independent of camera distance, ' +
           p1 + 'px vs ' + p2 + 'px');
    assert(Math.abs(p1 - o1) <= 3,
           'ortho and perspective agree on the gizmo screen size, ' +
           o1 + 'px vs ' + p1 + 'px');

    // =======================================================================
    // Picking follows the cursor, not the depth order.
    //
    // The handles are thin sticks radiating from one point, so near the pivot
    // every arm is inside the pick radius at once. Ranking those candidates by
    // distance-along-the-ray handed the pick to whichever arm leaned toward
    // the viewer: scanning straight along the visible +X arrow from a +Z
    // camera used to report "x z z x x x…", a Z hole punched through the
    // middle of X — and which axis stole it changed as the camera orbited.
    // =======================================================================
    function scanAxes(camera, y) {
        const c = makeCanvas(1);
        const s = sceneOf(c);
        if (!s) return '';
        s.setCamera(camera);
        flush();
        bro.gizmo.setMode('translate');
        attachTarget();

        let row = '';
        for (let px = 200; px <= 320; px += 3) {
            mouseMove(px, y);
            const h = bro.gizmo.hovered;
            row += (!h || h === 'none') ? '.' : h;
        }
        return row;
    }

    // Walking outward along the +X arm must never report another axis in the
    // middle of the run. A leading run of 'x' followed by misses is correct;
    // an interior non-x is the bug.
    for (const cam of [persp(10), { ...persp(10), position: [0.01, 0.01, 10] }]) {
        const row = scanAxes(cam, 150);
        const firstX = row.indexOf('x');
        assert(firstX >= 0, 'the +X arm is pickable somewhere along the scan: ' + row);
        const run = row.slice(firstX);
        const end = run.indexOf('.');
        const solid = end < 0 ? run : run.slice(0, end);
        assert(/^x+$/.test(solid),
               'no other axis interrupts the +X arm: ' + row);
    }

    // =======================================================================
    // Plane handles (XY / YZ / XZ) and the screen-facing rotate ring.
    //
    // The GizmoAxis enum has named these since the beginning but nothing
    // built or picked them, so they were unreachable; `hovered` could never
    // report them either.
    // =======================================================================
    // One sweep per mode, and it records WHERE each handle answered as well as
    // that it answered at all. Every later check that needs a point on a
    // handle reuses these coordinates instead of hunting for its own: the
    // scene is deterministic, so a second sweep would only rediscover them.
    // That matters because each injected move drives a full frame, and the
    // hunts used to cost ~46k of the test's 64k moves — fine on a GPU, minutes
    // on a software rasterizer in CI.
    //
    // `key` splits one handle into several buckets when a caller needs more
    // than one grab point on it (the rings want a left and a right sample).
    // Returns { counts, at } keyed by handle name and by bucket respectively.
    function surveyHandles(mode, camera, x0, x1, y0, y1, step, key) {
        const c = makeCanvas(1);
        const s = sceneOf(c);
        if (!s) return { counts: {}, at: {} };
        s.setCamera(camera);
        flush();
        bro.gizmo.setMode(mode);
        attachTarget();

        const counts = {}, at = {};
        for (let px = x0; px <= x1; px += step) {
            for (let py = y0; py <= y1; py += step) {
                mouseMove(px, py);
                const h = bro.gizmo.hovered;
                if (!h || h === 'none') continue;
                counts[h] = (counts[h] || 0) + 1;
                const k = key ? key(h, px, py) : h;
                if (!at[k]) at[k] = [px, py];
            }
        }
        return { counts: counts, at: at };
    }

    // An off-axis camera so all three planes present some area to the viewer.
    const angled = { fov: 60, near: 0.1, far: 1000,
                     position: [7, 6, 9], target: [0, 0, 0], up: [0, 1, 0] };

    // The step is 5px: every handle is many pixels wide even foreshortened, so
    // a finer grid only re-confirms the same hits at unnecessary cost.
    const tSurvey = surveyHandles('translate', angled, 130, 270, 80, 220, 5);
    for (const name of ['x', 'y', 'z', 'xy', 'yz', 'xz']) {
        assert(tSurvey.counts[name] > 0,
               'translate handle "' + name + '" is reachable, saw ' +
               JSON.stringify(tSurvey.counts));
    }

    // Bucketed by side as well as by handle, because the ring-speed check
    // below needs two well-separated grab points on each ring.
    const rSurvey = surveyHandles('rotate', angled, 100, 300, 50, 250, 5,
                                  (h, px) => h + ':' + (px < 200 ? 'L' : 'R'));
    for (const name of ['x', 'y', 'z', 'view']) {
        assert(rSurvey.counts[name] > 0,
               'rotate handle "' + name + '" is reachable, saw ' +
               JSON.stringify(rSurvey.counts));
    }

    // A plane drag must move in exactly the two axes it spans and leave the
    // third alone — that constraint is the whole point of the handle.
    function dragPlane(want) {
        const grab = tSurvey.at[want];
        if (!grab) return null;
        const c = makeCanvas(1);
        const s = sceneOf(c);
        if (!s) return null;
        s.setCamera(angled);
        flush();
        bro.gizmo.setMode('translate');
        const sel = attachTarget();

        const gx = grab[0], gy = grab[1];
        mouseMove(gx, gy);
        assert(bro.gizmo.hovered === want,
               'the ' + want + ' grab point from the survey still hovers it, got ' +
               bro.gizmo.hovered);
        mouseDown(gx, gy);
        mouseMove(gx + 40, gy + 25);
        mouseUp(gx + 40, gy + 25);
        flush();
        return sel;
    }

    const locked = { xy: 'z', yz: 'x', xz: 'y' };
    for (const plane of ['xy', 'yz', 'xz']) {
        const sel = dragPlane(plane);
        assert(sel, 'the ' + plane + ' plane handle could be grabbed');
        const free = ['x', 'y', 'z'].filter((a) => a !== locked[plane]);
        assert(Math.abs(sel[locked[plane]]) < 1e-5,
               plane + ' drag left ' + locked[plane] + ' untouched, got ' +
               sel[locked[plane]]);
        const moved = free.some((a) => Math.abs(sel[a]) > 1e-3);
        assert(moved, plane + ' drag moved along ' + free.join('/') +
                      ', got x=' + sel.x + ' y=' + sel.y + ' z=' + sel.z);
    }

    // =======================================================================
    // Rotate: equal mouse travel produces equal rotation, and the ring turns
    // the way it was dragged.
    //
    // Rotation used to be the angle subtended at the pivot, which varies
    // wildly for identical mouse travel — a drag pointing at the pivot sweeps
    // almost nothing, while the same drag across a ring whose ellipse passes
    // close to the pivot sweeps an enormous angle. Measured on one view, the
    // same 12px gesture gave 0.34 degrees on one ring and 16.09 on another,
    // and a single ring reversed direction between its near and far side.
    // Rotation is now arc-along-the-ring over ring radius.
    // =======================================================================
    function rotateHarness(camera) {
        const c = makeCanvas(1);
        const s = sceneOf(c);
        if (!s) return null;
        s.setCamera(camera);
        flush();
        bro.gizmo.setMode('rotate');

        const st = { q: [0, 0, 0, 1] };
        bro.gizmo.attach({
            position: () => [0, 0, 0],
            orientation: () => [0, 0, 0, 1],
            beginDrag: () => { st.q = [0, 0, 0, 1]; },
            translate: () => {},
            rotate: (x, y, z, w) => {
                const a = [x, y, z, w], b = st.q;
                st.q = [
                    a[3]*b[0] + a[0]*b[3] + a[1]*b[2] - a[2]*b[1],
                    a[3]*b[1] - a[0]*b[2] + a[1]*b[3] + a[2]*b[0],
                    a[3]*b[2] + a[0]*b[1] - a[1]*b[0] + a[2]*b[3],
                    a[3]*b[3] - a[0]*b[0] - a[1]*b[1] - a[2]*b[2],
                ];
            },
            scale: () => {},
            endDrag: () => {},
        });
        flush();

        // Total rotation in degrees, signed about `axis`.
        st.degrees = (axis) => {
            const q = st.q;
            const sw = q[3] < 0 ? -1 : 1;
            const v = [sw*q[0], sw*q[1], sw*q[2]];
            const m = Math.hypot(v[0], v[1], v[2]);
            if (m < 1e-12) return 0;
            const deg = 2 * Math.atan2(m, sw*q[3]) * 180 / Math.PI;
            const dot = (v[0]*axis[0] + v[1]*axis[1] + v[2]*axis[2]) / m;
            return deg * (dot < 0 ? -1 : 1);
        };
        st.drag = (px, py, dx, dy, axis) => {
            mouseDown(px, py);
            mouseMove(px + dx, py + dy);
            mouseUp(px + dx, py + dy);
            flush();
            return st.degrees(axis);
        };
        return st;
    }

    // --- direction: a ring behaves like a wheel -----------------------------
    // Face-on Z ring. Dragging down on its left edge and on its right edge
    // must turn it opposite ways by the same amount, exactly as a physical
    // wheel would. Getting this backwards is what made dragging feel inverted.
    {
        const h = rotateHarness({ fov: 60, near: 0.1, far: 1000,
                                  position: [0, 0, 9], target: [0, 0, 0], up: [0, 1, 0] });
        assert(h, 'rotate harness built');
        let left = -1, right = -1;
        for (let px = 100; px <= 300; px++) {
            mouseMove(px, 150);
            if (bro.gizmo.hovered === 'z') { if (left < 0) left = px; right = px; }
        }
        assert(left > 0 && right > left, 'found both edges of the face-on Z ring');

        const Z = [0, 0, 1];
        const dl = h.drag(left + 2, 150, 0, 12, Z);
        const dr = h.drag(right - 2, 150, 0, 12, Z);
        assert(Math.abs(dl) > 1, 'dragging the left edge rotated the ring, got ' + dl);
        assert((dl > 0) !== (dr > 0),
               'opposite edges turn opposite ways: left=' + dl + ' right=' + dr);
        assert(Math.abs(Math.abs(dl) - Math.abs(dr)) < 1.0,
               'both edges turn by the same amount: left=' + dl + ' right=' + dr);
    }

    // --- speed: identical travel, identical rotation ------------------------
    // From an angled view every ring is foreshortened differently. Dragging
    // the same distance must still rotate by the same amount. Direction is
    // handled by combining an x-drag and a y-drag: their magnitude is the
    // rotation for that travel regardless of which way the tangent points.
    {
        const axes = { x: [1, 0, 0], y: [0, 1, 0], z: [0, 0, 1] };
        // Grab points come from the rotate survey above — same camera, same
        // deterministic scene, so re-hunting them would find the same pixels.
        const grabs = {};
        for (const key of Object.keys(rSurvey.at)) {
            if (key.split(':')[0] !== 'view') grabs[key] = rSurvey.at[key];
        }
        const keys = Object.keys(grabs);
        assert(keys.length >= 4,
               'found several distinct ring grab points, got ' + keys.join(','));

        const mags = [];
        for (const key of keys) {
            const [px, py] = grabs[key];
            const axis = axes[key.split(':')[0]];
            const h = rotateHarness(angled);
            const a = h.drag(px, py, 12, 0, axis);
            const b = h.drag(px, py, 0, 12, axis);
            const mag = Math.hypot(a, b);
            mags.push({ key: key, mag: mag,
                        radius: Math.hypot(px - 200, py - 150) });
        }
        const lo = Math.min.apply(null, mags.map((m) => m.mag));
        const hi = Math.max.apply(null, mags.map((m) => m.mag));
        assert(lo > 0.5, 'every ring grab produced real rotation, got ' +
                         JSON.stringify(mags));
        // Was a 47x spread, then 2.6x once the angle was measured as arc over
        // the local radius. The rate is now pinned to the ring's face-on pixel
        // radius for the whole gesture, so foreshortening cannot move it at
        // all and this should sit at ~1.0.
        assert(hi / lo < 1.1,
               'equal mouse travel rotates equally across rings and grab ' +
               'points (max/min = ' + (hi / lo).toFixed(2) + '): ' +
               JSON.stringify(mags));
    }

    console.log('PASS gizmo drag');
}
