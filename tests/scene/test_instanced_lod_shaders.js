// Per-LOD brokernel shader specialization on InstancedMeshNode:
// 1. Multi-LOD node with auto-computed GPU cull spheres (no manual setInstanceCullSpheres)
//    and @knob-specialized .bk shaders per LOD (strictly decreasing fragment SPIR-V instruction counts).
// 2. Rendered color verification across distance bands: 6m (LOD 0 red), 28m (LOD 1 green),
//    80m (LOD 2 blue), 200m (culled past maxDistance 150m).
// 3. node.setShaderUniform(...) propagates across all LODs.
// 4. scene.raycast(...) falls back to LOD 0 BVH when base mesh is omitted.
// 5. Static shadow-page stability (single view-independent casting LOD: shadowMoving=0,
//    shadowPagesDrawn=0 once settled, visible shadow on floor).

const W = 256, H = 192;
const canvas = document.createElement('canvas');
canvas.setAttribute('width', String(W));
canvas.setAttribute('height', String(H));
document.body.appendChild(canvas);
flush();

const scene = canvas.getContext('scene');
if (!scene) {
    missingGpuContext('scene');
} else {
    scene.setToneMap({ mode: 'linear', gamma: 1.0 });
    scene.setExposure({ mode: 'fixed', ev: -Math.log2(1.2) });
    scene.setDither(false);
    scene.setBounce(false);
    scene.setAmbient({ color: [0.12, 0.12, 0.12] });

    scene.createLight({
        type: 'directional',
        direction: [0.35, -0.88, -0.32],
        color: [1, 1, 1],
        intensity: 2.0,
        castShadow: true,
        shadowDistance: 200,
    });

    // Floor to receive shadows from the multi-LOD instanced columns.
    scene.createMesh({
        mesh: 'box',
        halfW: 30, halfH: 0.5, halfD: 30,
        position: [0, -0.5, 0],
        color: [0.5, 0.5, 0.5],
        roughness: 0.9,
        castsShadow: false,
        receivesShadow: true,
    });

    // Parameterized .bk hook: @knob DETAIL_TIER gates compile-time dead-code
    // elimination of procedural detail stages so coarser LODs compile to
    // strictly fewer SPIR-V instructions; @knob TINT_MODE selects distinct
    // base colors per LOD (0=red, 1=green, 2=blue).
    const lodHookSrc = `
module hook;
import mesh;

@knob const DETAIL_TIER: i32 = 2;
@knob const TINT_MODE: i32 = 0;

struct Params {
    gain: f32,
}
@binding(4, 0) var params: uniform<Params>;

pub fn fragment(v: mesh::Vertex, s: mesh::Surface) -> mesh::Surface {
    var out = s;
    var acc: f32 = 0.0;
    let p0 = v.world_pos * 1.7;
    if (DETAIL_TIER >= 1) {
        let p1 = p0 * 2.03 + vec3<f32>(0.37, 0.71, 0.19);
        acc = acc + sin(p1.x + p1.y * 1.3) * cos(p1.z * 1.1 - p1.x * 0.9) * 0.005;
        let p2 = p1 * 2.11 + vec3<f32>(1.13, 0.41, 0.83);
        acc = acc + sin(p2.y - p2.z * 1.7) * cos(p2.x * 1.3 + p2.y * 0.6) * 0.004;
    }
    if (DETAIL_TIER >= 2) {
        let p3 = p0 * 4.31 + vec3<f32>(0.91, 1.37, 0.29);
        acc = acc + sin(p3.x * 1.9 + p3.z * 1.4) * cos(p3.y * 2.3 - p3.x * 1.2) * 0.003;
        let p4 = p3 * 1.97 + vec3<f32>(0.53, 0.17, 1.21);
        acc = acc + sin(p4.z * 2.7 - p4.y * 1.1) * cos(p4.x * 1.7 + p4.z * 0.8) * 0.002;
        out.normal = normalize(out.normal + vec3<f32>(acc, 0.0, -acc));
    }
    let g = max(params.gain, 0.05);
    var col = vec3<f32>(0.85, 0.12, 0.12);
    if (TINT_MODE == 1) {
        col = vec3<f32>(0.12, 0.85, 0.12);
    } else if (TINT_MODE == 2) {
        col = vec3<f32>(0.12, 0.25, 0.92);
    }
    out.base_color = clamp(col * g + vec3<f32>(acc * 0.1), vec3<f32>(0.0), vec3<f32>(1.0));
    out.emissive = col * (0.35 * g);
    out.roughness = 0.7;
    out.metallic = 0.0;
    return out;
}
`;

    // Two instances: instance 0 at (0, 2, 0) (4x4x4 box), instance 1 at (12, 2, 0).
    const instData = new Float32Array([
        1, 0, 0, 0,   0, 1, 0, 2,   0, 0, 1, 0,   1, 1, 1, 1,
        1, 0, 0, 12,  0, 1, 0, 2,   0, 0, 1, 0,   1, 1, 1, 1,
    ]);

    const node = scene.createInstancedMesh({
        instances: instData,
        castsShadow: true,
        receivesShadow: true,
        module: lodHookSrc,
        file: 'lod_hook.bk',
        knobs: { DETAIL_TIER: 2, TINT_MODE: 0 },
        uniforms: { gain: 1.0 },
        lods: [
            { mesh: 'box', halfW: 2, halfH: 2, halfD: 2, minDistance: 0,  maxDistance: 15,  knobs: { DETAIL_TIER: 2, TINT_MODE: 0 } },
            { mesh: 'box', halfW: 2, halfH: 2, halfD: 2, minDistance: 15, maxDistance: 45,  knobs: { DETAIL_TIER: 1, TINT_MODE: 1 } },
            { mesh: 'box', halfW: 2, halfH: 2, halfD: 2, minDistance: 45, maxDistance: 150, knobs: { DETAIL_TIER: 0, TINT_MODE: 2 } },
        ],
    });

    assert(node.lodCount === 3, `expected lodCount === 3, got ${node.lodCount}`);

    function renderFrames(n) {
        for (let i = 0; i < n; i++) {
            advanceTime(16);
            flush();
        }
    }

    function sampleRegion(px, x0, y0, x1, y1) {
        let r = 0, g = 0, b = 0, n = 0;
        for (let y = y0; y < y1; y++) {
            for (let x = x0; x < x1; x++) {
                const idx = (y * W + x) * 4;
                r += px[idx]; g += px[idx + 1]; b += px[idx + 2];
                n++;
            }
        }
        return [r / n, g / n, b / n];
    }

    // --- 1. Per-LOD shaderStats() instruction count specialization ---
    const stats = node.shaderStats();
    assert(stats && Array.isArray(stats.lods) && stats.lods.length === 3,
        `expected shaderStats().lods.length === 3, got ${JSON.stringify(stats)}`);
    const i0 = stats.lods[0].fragment.instructions;
    const i1 = stats.lods[1].fragment.instructions;
    const i2 = stats.lods[2].fragment.instructions;
    assert(i0 > i1 && i1 > i2,
        `expected decreasing SPIR-V fragment instructions across LODs: lod0=${i0}, lod1=${i1}, lod2=${i2}`);

    // --- 2. Distance-band rendering with auto-computed GPU cull spheres ---
    // Camera at 6m -> LOD 0 (red)
    scene.setCamera({ eye: [0, 2, 6], target: [0, 2, 0], up: [0, 1, 0], fov: 50, near: 0.2, far: 400 });
    renderFrames(6);
    let px = scene.captureFrame().data;
    const c0 = sampleRegion(px, 118, 86, 138, 106);
    assert(c0[0] > c0[1] * 2.2 && c0[0] > c0[2] * 2.2 && c0[0] > 80,
        `LOD 0 at 6m should be red, got rgb=(${c0.map(v => v.toFixed(1)).join(',')})`);

    // Camera at 28m (well past 15 * 1.35 = 20.25m, inside 45m) -> LOD 1 (green)
    scene.setCamera({ eye: [0, 2, 28], target: [0, 2, 0], up: [0, 1, 0], fov: 50, near: 0.2, far: 400 });
    renderFrames(6);
    px = scene.captureFrame().data;
    const c1 = sampleRegion(px, 122, 90, 134, 102);
    assert(c1[1] > c1[0] * 2.2 && c1[1] > c1[2] * 2.2 && c1[1] > 80,
        `LOD 1 at 28m should be green, got rgb=(${c1.map(v => v.toFixed(1)).join(',')})`);

    // Camera at 80m (well past 45 * 1.35 = 60.75m, inside 150m) -> LOD 2 (blue)
    scene.setCamera({ eye: [0, 2, 80], target: [0, 2, 0], up: [0, 1, 0], fov: 20, near: 0.5, far: 400 });
    renderFrames(6);
    px = scene.captureFrame().data;
    const c2 = sampleRegion(px, 123, 91, 133, 101);
    assert(c2[2] > c2[0] * 2.2 && c2[2] > c2[1] * 1.8 && c2[2] > 80,
        `LOD 2 at 80m should be blue, got rgb=(${c2.map(v => v.toFixed(1)).join(',')})`);

    // --- 3. node.setShaderUniform propagates to per-LOD specialized shaders ---
    node.setShaderUniform('gain', 0.35);
    renderFrames(4);
    px = scene.captureFrame().data;
    const c2Dim = sampleRegion(px, 123, 91, 133, 101);
    assert(c2Dim[2] < c2[2] * 0.6,
        `setShaderUniform('gain', 0.35) should dim LOD 2 blue: before=${c2[2].toFixed(1)} after=${c2Dim[2].toFixed(1)}`);
    node.setShaderUniform('gain', 1.0);

    // Camera at 200m (past LOD 2 maxDistance 150m) -> culled (background only, not blue)
    scene.setCamera({ eye: [0, 2, 200], target: [0, 2, 0], up: [0, 1, 0], fov: 12, near: 1.0, far: 400 });
    renderFrames(6);
    px = scene.captureFrame().data;
    const cFar = sampleRegion(px, 123, 91, 133, 101);
    assert(cFar[2] < 40,
        `Past maxDistance (200m > 150m) instances should be culled, got rgb=(${cFar.map(v => v.toFixed(1)).join(',')})`);

    // --- 4. Raycast against LOD-only InstancedMeshNode falls back to LOD 0 BVH ---
    const hit0 = scene.raycast([0, 2, 10], [0, 0, -1], 50);
    assert(hit0 && hit0.hit && hit0.instance === 0, `expected raycast hit instance 0, got ${JSON.stringify(hit0)}`);
    const hit1 = scene.raycast([12, 2, 10], [0, 0, -1], 50);
    assert(hit1 && hit1.hit && hit1.instance === 1, `expected raycast hit instance 1, got ${JSON.stringify(hit1)}`);

    // --- 5. Static shadow-page stability & visible shadow cast by single shadow LOD ---
    // From the side the light throws the shadow to (+x, -z), so the floor in
    // it is in view, not behind the box.
    scene.setCamera({ eye: [12, 14, -16], target: [2, 0, -2], up: [0, 1, 0], fov: 45, near: 0.2, far: 300 });
    renderFrames(35);
    const csBefore = scene.cullStats();
    assert(csBefore.shadowMoving.length === 0,
        `static multi-LOD instanced node should not be shadowMoving, got [${csBefore.shadowMoving}]`);
    assert(csBefore.shadowPagesDrawn === 0,
        `settled static multi-LOD shadow pages should draw 0 pages, got ${csBefore.shadowPagesDrawn}`);

    // Sample shaded vs lit floor pixels to confirm the single shadow-casting LOD actually casts a shadow.
    px = scene.captureFrame().data;
    // (3, -3) is past the box's footprint, in its shadow (a ray toward the
    // light from it meets the box at y = 3); (6, -8) is clear floor.
    const pLit = scene.projectLocal([6, 0.05, -8]);
    const pShadow = scene.projectLocal([3, 0.05, -3]);
    assert(pLit && pShadow, 'expected floor sample points to project into view');
    const litRgb = sampleRegion(px, Math.round(pLit.x) - 2, Math.round(pLit.y) - 2, Math.round(pLit.x) + 3, Math.round(pLit.y) + 3);
    const shRgb = sampleRegion(px, Math.round(pShadow.x) - 2, Math.round(pShadow.y) - 2, Math.round(pShadow.x) + 3, Math.round(pShadow.y) + 3);
    const litLum = litRgb[0] + litRgb[1] + litRgb[2];
    const shLum = shRgb[0] + shRgb[1] + shRgb[2];
    assert(litLum > shLum * 1.4,
        `expected multi-LOD caster shadow on floor: litLum=${litLum.toFixed(1)}, shLum=${shLum.toFixed(1)}`);

    console.log(`PASS test_instanced_lod_shaders (instrs: ${i0}/${i1}/${i2}, lit=${litLum.toFixed(0)} shadow=${shLum.toFixed(0)})`);
}
