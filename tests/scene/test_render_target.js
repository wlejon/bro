// Render-target plumbing in the 3D scene renderer: the depth-texture FBO
// attachment (post-tonemap unlit-overlay occlusion), soft particles
// (scene-depth alpha fade in draw/particles.bk, gated per Particles3DNode by
// `softness`), setRenderScale (internal FBO chain at canvas * scale), and
// setMSAA (multisampled HDR passes resolved before tonemap), alone and all in
// one frame. One small scene throughout: each case shows or hides its nodes
// and sets MSAA / render scale back when it is done.
// Exercises src/scene/scene_renderer.cpp (render targets and resolve
// ordering), vulkan/frame/pass_snapshot.cpp (scene-depth snapshot blit),
// vulkan/post/pass_postfx.cpp (shared depth attachment, scaled chains), and
// the setRenderScale / setMSAA / softness natives in
// src/bronze_host/native_scene_*.cpp.

function near(a, b, tol, label) {
    assert(Math.abs(a - b) < tol, `${label}: ${a} vs ${b}`);
}

// Mean of one channel (0=r 1=g 2=b 3=a) over a pixel rect.
function regionChannel(img, ch, x0, y0, x1, y1) {
    let sum = 0, n = 0;
    for (let y = y0; y < y1; y++) {
        for (let x = x0; x < x1; x++) {
            sum += img.data[(y * img.width + x) * 4 + ch];
            n++;
        }
    }
    return n ? sum / n : 0;
}

function centerChannel(img, ch, r) {
    const cx = Math.floor(img.width / 2), cy = Math.floor(img.height / 2);
    return regionChannel(img, ch, cx - r, cy - r, cx + r, cy + r);
}

// Count pixels whose red channel is neither background-dark nor interior-
// bright — the fractional-coverage pixels MSAA produces along an edge.
function intermediateCount(img) {
    let n = 0;
    for (let i = 0; i < img.data.length; i += 4) {
        const r = img.data[i];
        if (r > 30 && r < 225) n++;
    }
    return n;
}

// 64 px: the unit box at the centre spans about 16 px.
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
    scene.setCamera({ fov: 60, near: 0.1, far: 100, position: [0, 0, 4], target: [0, 0, 0] });
    scene.setToneMap({ mode: 'linear', gamma: 1.0 });
    assert(scene.renderScale === 1, 'renderScale defaults to 1');
    assert(scene.msaa === 0, 'msaa defaults to 0 (off)');

    // =====================================================================
    // The post-tonemap unlit overlay depth-tests against the scene (it
    // shares the mesh FBO's depth attachment, a texture). An unlit green box
    // hidden behind an opaque red box stays hidden — with and without MSAA
    // (the resolved depth path) — and drawn once nothing is in front.
    // =====================================================================
    const red = scene.createMesh({ mesh: 'box', color: '#ff0000', z: 0 });
    const green = scene.createMesh({ mesh: 'box', color: '#00ff00', z: -2, unlit: true });
    for (const samples of [0, 4]) {
        scene.setMSAA(samples);
        const img = scene.captureFrame();
        const r = centerChannel(img, 0, 4), g = centerChannel(img, 1, 4);
        assert(r > 60, `[msaa=${samples}] front box renders red (${r})`);
        assert(g < 20, `[msaa=${samples}] unlit overlay is occluded by scene depth (${g})`);
    }
    scene.setMSAA(0);
    red.visible = false;
    const g = centerChannel(scene.captureFrame(), 1, 4);
    assert(g > 200, `unoccluded unlit mesh draws at authored color (${g})`);
    green.visible = false;

    // =====================================================================
    // Soft particles: a red particle hovering 0.25 world units in front of
    // a wall. softness 2.0 => alpha *= gap/softness = 0.125, so the patch
    // dims by ~8x vs softness 0. With no wall behind (depth = far) the fade
    // factor saturates at 1 and brightness returns. The depth snapshot must
    // source the resolved depth, so the fade holds under MSAA, and with a
    // render scale on top.
    // =====================================================================
    const wall = scene.createMesh({ mesh: 'box', halfW: 2, halfH: 2, halfD: 0.05, z: -2, color: '#000020' });
    const em = scene.createParticles3D({
        seed: 7, rate: 0, burst: 1, maxParticles: 4,
        lifetime: 10, velocity: { speed: 0 },
        position: [0, 0, -1.7],
        size: { start: 0.8, end: 0.8 },
        color: { start: '#ff0000', end: '#ff0000' },
        softness: 2.0,
    });
    assert(Math.abs(em.softness - 2.0) < 1e-6, `softness opt round-trips through the getter (${em.softness})`);
    advanceTime(66);
    const soft = centerChannel(scene.captureFrame(), 0, 3);
    // The live setter takes effect the next frame.
    em.softness = 0;
    const hard = centerChannel(scene.captureFrame(), 0, 3);
    assert(hard > 40, `hard particle is clearly visible over the wall (${hard})`);
    assert(soft < hard * 0.3, `softness fades alpha near intersecting geometry (${soft} vs ${hard})`);
    assert(soft > 3, `soft particle fades, not vanishes (${soft})`);
    em.softness = 2.0;
    wall.visible = false;
    const noWall = centerChannel(scene.captureFrame(), 0, 3);
    assert(noWall > hard * 0.8, `no geometry behind -> no fade (${noWall} vs ${hard})`);
    wall.visible = true;
    scene.setMSAA(4);
    const softMsaa = centerChannel(scene.captureFrame(), 0, 3);
    assert(softMsaa < hard * 0.3, `soft fade works under MSAA (${softMsaa} vs ${hard})`);
    // MSAA + render scale + soft particles in one frame.
    scene.setRenderScale(0.5);
    const both = scene.captureFrame();
    assert(both.width === SIZE / 2, `combined frame renders at scale (${both.width})`);
    const bothRed = centerChannel(both, 0, 2);
    assert(bothRed > 1 && bothRed < hard * 0.3, `soft particle still fades with MSAA + scale (${bothRed})`);
    scene.setRenderScale(1);
    scene.setMSAA(0);
    em.destroy();
    wall.visible = false;

    // =====================================================================
    // Render scale: internal targets shrink to canvas * scale (captureFrame
    // reads the internal target, so dimensions expose it) while the scene
    // still renders. Clamped to [0.25, 2.0].
    // =====================================================================
    red.visible = true;
    assert(scene.renderScale === 1, 'renderScale is back at 1');
    const full = scene.captureFrame();
    assert(full.width === SIZE && full.height === SIZE,
        `scale 1 renders at canvas size (${full.width}x${full.height})`);
    assert(centerChannel(full, 0, 4) > 60, `box renders at scale 1 (${centerChannel(full, 0, 4)})`);

    scene.setRenderScale(0.5);
    near(scene.renderScale, 0.5, 1e-6, 'setRenderScale getter round-trips');
    const half = scene.captureFrame();
    assert(half.width === SIZE / 2 && half.height === SIZE / 2,
        `scale 0.5 halves the internal target (${half.width}x${half.height})`);
    const halfRed = centerChannel(half, 0, 2);
    assert(halfRed > 60, `scene still renders at scale 0.5 (${halfRed})`);
    const halfCorner = regionChannel(half, 0, 0, 0, 4, 4);
    assert(halfCorner < 10, `corners stay empty at scale 0.5 (${halfCorner})`);

    // Property-setter path + supersampling.
    scene.renderScale = 2;
    const dbl = scene.captureFrame();
    assert(dbl.width === SIZE * 2, `scale 2 supersamples (${dbl.width})`);
    assert(centerChannel(dbl, 0, 8) > 60, 'scene renders at scale 2');

    // Clamping.
    scene.setRenderScale(0.05);
    near(scene.renderScale, 0.25, 1e-6, 'scale clamps up to 0.25');
    scene.setRenderScale(9);
    near(scene.renderScale, 2.0, 1e-6, 'scale clamps down to 2.0');
    scene.setRenderScale(1);
    assert(scene.captureFrame().width === SIZE, 'scale 1 restores canvas-sized target');
    red.visible = false;

    // =====================================================================
    // MSAA: a rotated white box on black background. Binary rasterization
    // leaves edge pixels either full or empty; MSAA resolve produces
    // fractional-coverage intermediates along the slanted edges.
    // =====================================================================
    scene.setAmbient([1, 1, 1]);
    scene.createMesh({ mesh: 'box', color: '#ffffff', rz: 30 });

    assert(scene.msaa === 0, 'msaa is back at 0 (off)');
    const off =scene.captureFrame();
    const offMid = intermediateCount(off);
    scene.setMSAA(4);
    assert(scene.msaa === 4, 'setMSAA getter round-trips');
    const on = scene.captureFrame();
    const onMid = intermediateCount(on);
    assert(centerChannel(off, 0, 4) > 200 && centerChannel(on, 0, 4) > 200,
        'box interior stays solid white with and without MSAA');
    assert(onMid >= offMid + 10, `MSAA smooths the slanted edges (intermediates ${offMid} -> ${onMid})`);

    // Toggle back off: edge crispness returns.
    scene.setMSAA(0);
    const offAgain = intermediateCount(scene.captureFrame());
    assert(offAgain < onMid, `setMSAA(0) turns multisampling back off (${offAgain} vs ${onMid})`);

    // 1 sample is off; property-setter path works.
    scene.setMSAA(1);
    assert(scene.msaa === 0, 'setMSAA(1) means off');
    scene.msaa = 8;
    assert(scene.msaa === 8, 'msaa property setter works');

    console.log(`render target: particle hard ${hard.toFixed(1)} soft ${soft.toFixed(1)} msaa ${softMsaa.toFixed(1)} scaled ${bothRed.toFixed(1)} no wall ${noWall.toFixed(1)}; edges ${offMid} -> ${onMid} -> ${offAgain}`);
    console.log('render target tests passed');
}
