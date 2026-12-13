// bro.gizmo — drag math under scaled and orthographic views, picking, plane
// handles and ring rotation, all through the real input path
// (mouseDown/mouseMove), so routing and picking stay covered.
//
// Two bugs this pins made the gizmo hard to use in exactly the views an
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
//      (which changes the half-height) failed to resize it.
//
// Every injected move renders a frame, so the whole test shares one canvas
// and scene (camera, mode and handlers reset per case), draws it at a quarter
// of its size (picking reads the canvas's layout size and the camera, not the
// render target), and samples the handles on coarse grids: each handle is
// many pixels wide, so a finer grid only re-confirms the same hits.

const c = document.createElement('canvas');
c.setAttribute('width', '400');
c.setAttribute('height', '300');
c.style.position = 'absolute';
c.style.left = '0px';
c.style.top = '0px';
c.style.width = '400px';
c.style.height = '300px';
c.style.transformOrigin = '0 0';
document.body.appendChild(c);
flush();
const s = c.getContext('scene');

// Point the shared scene at `camera` with the gizmo in `mode`.
function view(camera, mode, cssScale = 1) {
    c.style.transform = cssScale === 1 ? 'none' : 'scale(' + cssScale + ')';
    s.setCamera(camera);
    flush();
    bro.gizmo.setMode(mode);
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

const hoveredAt = (px, py) => {
    mouseMove(px, py);
    const h = bro.gizmo.hovered;
    return (!h || h === 'none') ? '.' : h;
};

if (!s) {
    missingGpuContext('scene');
} else {
    // The bounce light's gather and full-size pixels cost CPU rasterizers
    // dearly and are not what is tested.
    s.setBounce(false);
    s.setRenderScale(0.25);

    // =======================================================================
    // A CSS transform on the canvas must not change what a drag does.
    //
    // The gesture is expressed in CANVAS coordinates and multiplied into
    // screen space by the scale, so every run is the same gesture as far as
    // the scene is concerned and must produce the same world-space delta.
    // =======================================================================
    const dragAlongX = (cssScale) => {
        view({ fov: 60, near: 0.1, far: 100, position: [0, 0, 8], target: [0, 0, 0], up: [0, 1, 0] },
             'translate', cssScale);
        const sel = attachTarget();
        const y = 150 * cssScale;
        mouseMove(240 * cssScale, y);
        mouseDown(240 * cssScale, y);
        mouseMove(280 * cssScale, y);
        mouseUp(280 * cssScale, y);
        flush();
        return sel;
    };

    const plain = dragAlongX(1);
    assert(plain.grabbed, 'the +X handle was grabbed in an unscaled view');
    assert(plain.x > 0.1, 'the unscaled drag moved the target, dx=' + plain.x);
    for (const scale of [2, 0.5]) {
        const scaled = dragAlongX(scale);
        assert(scaled.grabbed, 'the +X handle was grabbed under CSS scale(' + scale + ')');
        assert(Math.abs(scaled.x - plain.x) < 1e-3,
               'CSS scale(' + scale + ') left the drag unchanged: expected dx=' +
               plain.x + ', got ' + scaled.x);
    }
    c.style.transform = 'none';

    // =======================================================================
    // Screen-stable size: the gizmo occupies the same number of screen pixels
    // regardless of camera distance, ortho zoom, or projection mode.
    //
    // Measured as the last pixel right of the pivot that still hovers the +X
    // handle — its on-screen extent: a 6 px walk out to the first miss past
    // the handle, then pixel steps back over the gap.
    // =======================================================================
    function handleExtent(camera) {
        view(camera, 'translate');
        attachTarget();
        let last = -1;
        for (let px = 200; px < 399; px += 6) {
            if (hoveredAt(px, 150) === 'x') last = px;
            else if (last >= 0) break;
        }
        if (last < 0) return -1;
        for (let px = last + 1; px < Math.min(last + 6, 399); px++) {
            if (hoveredAt(px, 150) !== 'x') break;
            last = px;
        }
        return last - 200;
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
    for (const dist of [3, 40]) {
        const oN = handleExtent(ortho(dist, 10));
        assert(Math.abs(oN - o1) <= 2,
               'ortho gizmo size is independent of camera distance: dist=1 gave ' +
               o1 + 'px, dist=' + dist + ' gave ' + oN + 'px');
    }
    // Zooming an ortho camera (changing `size`) must likewise keep it stable.
    for (const size of [2, 50]) {
        const oz = handleExtent(ortho(5, size));
        assert(Math.abs(oz - o1) <= 2,
               'ortho gizmo size is independent of zoom: size=10 gave ' + o1 +
               'px, size=' + size + ' gave ' + oz + 'px');
    }
    // Perspective stays stable too, and the two projection modes agree —
    // they are both targeting the same pixel size.
    const p1 = handleExtent(persp(5));
    const p2 = handleExtent(persp(15));
    assert(Math.abs(p2 - p1) <= 2,
           'perspective gizmo size is independent of camera distance, ' + p1 + 'px vs ' + p2 + 'px');
    assert(Math.abs(p1 - o1) <= 3,
           'ortho and perspective agree on the gizmo screen size, ' + o1 + 'px vs ' + p1 + 'px');

    // =======================================================================
    // Picking follows the cursor, not the depth order.
    //
    // Near the pivot every arm is inside the pick radius at once. Ranking
    // those candidates by distance-along-the-ray handed the pick to whichever
    // arm leaned toward the viewer: scanning along the visible +X arrow from
    // a +Z camera reported "x z z x x x…", a Z hole punched through X.
    // Walking outward along the +X arm must never report another axis in the
    // middle of the run.
    // =======================================================================
    for (const cam of [persp(10), { ...persp(10), position: [0.01, 0.01, 10] }]) {
        view(cam, 'translate');
        attachTarget();
        let row = '';
        for (let px = 200; px <= 320; px += 3) row += hoveredAt(px, 150);
        const firstX = row.indexOf('x');
        assert(firstX >= 0, 'the +X arm is pickable somewhere along the scan: ' + row);
        const run = row.slice(firstX);
        const end = run.indexOf('.');
        const solid = end < 0 ? run : run.slice(0, end);
        assert(/^x+$/.test(solid), 'no other axis interrupts the +X arm: ' + row);
    }

    // =======================================================================
    // Plane handles (XY / YZ / XZ) and the screen-facing rotate ring are
    // built and picked. One sweep per mode records WHERE each handle answered;
    // later checks reuse those points (the scene is deterministic).
    // `key` splits a handle into buckets when a caller needs more than one
    // grab point on it (the rings want a left and a right sample).
    // =======================================================================
    function surveyHandles(mode, camera, x0, x1, y0, y1, step, key) {
        view(camera, mode);
        attachTarget();
        const counts = {}, at = {};
        for (let px = x0; px <= x1; px += step) {
            for (let py = y0; py <= y1; py += step) {
                const h = hoveredAt(px, py);
                if (h === '.') continue;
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

    // (8 px for the translate sweep: the plane quads answer on only a few
    // points of a 10 px grid.)
    const tSurvey = surveyHandles('translate', angled, 130, 270, 80, 220, 8);
    for (const name of ['x', 'y', 'z', 'xy', 'yz', 'xz']) {
        assert(tSurvey.counts[name] > 0,
               'translate handle "' + name + '" is reachable, saw ' + JSON.stringify(tSurvey.counts));
    }
    const rSurvey = surveyHandles('rotate', angled, 100, 300, 50, 250, 10,
                                  (h, px) => h + ':' + (px < 200 ? 'L' : 'R'));
    for (const name of ['x', 'y', 'z', 'view']) {
        assert(rSurvey.counts[name] > 0,
               'rotate handle "' + name + '" is reachable, saw ' + JSON.stringify(rSurvey.counts));
    }

    // A plane drag must move in exactly the two axes it spans and leave the
    // third alone — that constraint is the whole point of the handle.
    const locked = { xy: 'z', yz: 'x', xz: 'y' };
    view(angled, 'translate');
    for (const plane of ['xy', 'yz', 'xz']) {
        const grab = tSurvey.at[plane];
        assert(grab, 'the ' + plane + ' plane handle could be grabbed');
        const sel = attachTarget();
        const [gx, gy] = grab;
        assert(hoveredAt(gx, gy) === plane,
               'the ' + plane + ' grab point from the survey still hovers it, got ' + bro.gizmo.hovered);
        mouseDown(gx, gy);
        mouseMove(gx + 40, gy + 25);
        mouseUp(gx + 40, gy + 25);
        flush();
        const free = ['x', 'y', 'z'].filter((a) => a !== locked[plane]);
        assert(Math.abs(sel[locked[plane]]) < 1e-5,
               plane + ' drag left ' + locked[plane] + ' untouched, got ' + sel[locked[plane]]);
        assert(free.some((a) => Math.abs(sel[a]) > 1e-3),
               plane + ' drag moved along ' + free.join('/') +
               ', got x=' + sel.x + ' y=' + sel.y + ' z=' + sel.z);
    }

    // =======================================================================
    // Rotate: equal mouse travel produces equal rotation, and the ring turns
    // the way it was dragged.
    //
    // Rotation used to be the angle subtended at the pivot, which varies
    // wildly for identical mouse travel (the same 12px gesture gave 0.34
    // degrees on one ring and 16.09 on another, and a single ring reversed
    // direction between its near and far side). It is now arc-along-the-ring
    // over the ring's face-on pixel radius.
    // =======================================================================
    function rotateHarness(camera) {
        view(camera, 'rotate');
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
    // must turn it opposite ways by the same amount, as a physical wheel
    // would. Getting this backwards is what made dragging feel inverted.
    {
        const h = rotateHarness({ fov: 60, near: 0.1, far: 1000,
                                  position: [0, 0, 9], target: [0, 0, 0], up: [0, 1, 0] });
        let left = -1, right = -1;
        for (let px = 100; px <= 300; px += 4) {
            if (hoveredAt(px, 150) === 'z') { if (left < 0) left = px; right = px; }
        }
        assert(left > 0 && right > left, 'found both edges of the face-on Z ring');
        const Z = [0, 0, 1];
        const dl = h.drag(left, 150, 0, 12, Z);
        const dr = h.drag(right, 150, 0, 12, Z);
        assert(Math.abs(dl) > 1, 'dragging the left edge rotated the ring, got ' + dl);
        assert((dl > 0) !== (dr > 0), 'opposite edges turn opposite ways: left=' + dl + ' right=' + dr);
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
        const keys = Object.keys(rSurvey.at).filter((k) => k.split(':')[0] !== 'view');
        assert(keys.length >= 4, 'found several distinct ring grab points, got ' + keys.join(','));
        const h = rotateHarness(angled);
        const mags = [];
        for (const key of keys) {
            const [px, py] = rSurvey.at[key];
            const axis = axes[key.split(':')[0]];
            const a = h.drag(px, py, 12, 0, axis);
            const b = h.drag(px, py, 0, 12, axis);
            mags.push({ key: key, mag: Math.hypot(a, b) });
        }
        const lo = Math.min.apply(null, mags.map((m) => m.mag));
        const hi = Math.max.apply(null, mags.map((m) => m.mag));
        assert(lo > 0.5, 'every ring grab produced real rotation, got ' + JSON.stringify(mags));
        // Was a 47x spread, then 2.6x; the rate is now pinned to the ring's
        // face-on pixel radius, so this sits at ~1.0.
        assert(hi / lo < 1.1,
               'equal mouse travel rotates equally across rings and grab points (max/min = ' +
               (hi / lo).toFixed(2) + '): ' + JSON.stringify(mags));
    }

    console.log('gizmo: dx ' + plain.x.toFixed(4) + ', extent ortho ' + o1 + 'px persp ' + p1 + 'px, translate ' +
                JSON.stringify(tSurvey.counts) + ', rotate ' + JSON.stringify(rSurvey.counts));
    console.log('PASS gizmo drag');
}
