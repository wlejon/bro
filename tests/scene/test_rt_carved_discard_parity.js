// Verification test for Milestone 2:
//   1. Carved-surface parity: a terrain mesh with `terrain_carve.bk` (`voxeldag::is_carved_at` +
//      `discard_fragment()`) over a `VoxelWorldNode` cave lets hardware `scene.raycastBatch` and
//      `scene.raycastTensor` pass straight through the carved cave mouth to hit the interior cave
//      floor, while rays outside the carved volume hit the uncarved terrain surface.
//   2. General `.bk` `discard_fragment()` parity: a procedural grating mesh (no voxels) calling
//      `discard_fragment()` lets `scene.raycastBatch` / `scene.raycastTensor` pass through the
//      discarded gaps to hit a backdrop wall behind it, while hitting the solid bars.

bro.tensor.init();

const canvas = document.createElement('canvas');
canvas.setAttribute('width', '128');
canvas.setAttribute('height', '128');
document.body.appendChild(canvas);
flush();

const scene = canvas.getContext('scene');
if (!scene) {
    missingGpuContext('scene');
} else {
    scene.setToneMap('linear', 1.0);
    scene.setAmbient(0.25, 0.25, 0.28);
    scene.createLight({ kind: 'directional', direction: [-0.2, -0.9, -0.3], color: '#ffffff', intensity: 3.0 });

    // 1. VoxelWorldNode cave at center [0, -2, 0], voxelSize 0.5, maxDepth 2 -> 8m cube:
    //    x:[-4..4], y:[-6..2], z:[-4..4].
    //    Carve a cave mouth through y:[ -3 .. +1 ] around x:[-1.5..1.5], z:[-1.5..1.5],
    //    and place a solid cave floor slab at y:[-4 .. -3] (top at y = -3.0).
    const vd = bro.voxeldag.createWorld(scene);
    const carveArch = vd.addArchetypeFromBox([0.0, 0.0, 0.0, 0.0], 0, { state: 'carve' });
    const floorArch = vd.addArchetypeFromBox([0.9, 0.45, 0.15, 1.0], 0, { state: 'solid' });
    const reg = vd.addRegion({
        center: [0, -2, 0],
        right: [1, 0, 0],
        up: [0, 1, 0],
        forward: [0, 0, 1],
        voxelSize: 0.5,
        maxDepth: 2,
        castShadow: false,
    });
    // Place cave floor at y=[-4..-2] (iy=1 -> [-4..-2]) and carve above it (iy=2,3 -> [-2..+2]) in center cells (ix=1..2, iz=1..2)
    // Wait: 4x4x4 cells of 2m each across [-4..4]x[-6..2]x[-4..4]:
    //   iy=0: [-6..-4], iy=1: [-4..-2] (top = -2.0), iy=2: [-2..0], iy=3: [0..+2]
    //   ix=1,2: [-2..+2], iz=1,2: [-2..+2]
    for (let iz = 1; iz <= 2; iz++) {
        for (let ix = 1; ix <= 2; ix++) {
            vd.place(reg, ix, 1, iz, floorArch, 2); // solid orange cave floor with top at y = -2.0
            vd.place(reg, ix, 2, iz, carveArch, 2); // carved void [-2..0]
            vd.place(reg, ix, 3, iz, carveArch, 2); // carved void [0..+2] spanning y = 0.0 terrain!
        }
    }
    const bufs = vd.buffers();

    // Flat terrain plane at y = 0.0 with `terrain_carve.bk` fragment discard shader
    const ground = scene.createMesh({ mesh: Mesh.plane(20, 20, 16, 16), color: '#2e8b3c', roughness: 0.85 });
    ground.name = 'CarvedTerrain';
    ground.position = [0, 0, 0];
    ground.setShaderModule(`
        import scene;
        import mesh;
        import voxeldag;
        struct Params { region_count: f32, anim_tick: f32, pad0: f32, pad1: f32 }
        @binding(4, 0) var params: uniform<Params>;
        @binding(4, 14) var regions: read_buffer<vec4<f32>>;
        @binding(4, 15) var nodes: read_buffer<vec4<u32>>;
        @binding(4, 16) var children: read_buffer<u32>;
        @binding(4, 17) var bricks: read_buffer<vec4<u32>>;
        @binding(4, 18) var anim_clips: read_buffer<vec4<u32>>;
        @binding(4, 19) var anim_frames: read_buffer<u32>;

        pub fn fragment(v: mesh::Vertex, s: mesh::Surface) -> mesh::Surface {
            let wp = v.world_pos + scene::camera.eye_world.xyz;
            if (voxeldag::is_carved_at(wp, params.region_count as u32, params.anim_tick as u32,
                                         regions, nodes, children, bricks, anim_clips, anim_frames)) {
                discard_fragment();
            }
            return s;
        }
    `, 'terrain_carve_test.bk');
    ground.setShaderUniform('region_count', bufs.regionCount);
    ground.setShaderUniform('anim_tick', 0);
    ground.setShaderBuffer('regions', bufs.regions);
    ground.setShaderBuffer('nodes', bufs.nodes);
    ground.setShaderBuffer('children', bufs.children);
    ground.setShaderBuffer('bricks', bufs.bricks);
    ground.setShaderBuffer('anim_clips', bufs.animClips);
    ground.setShaderBuffer('anim_frames', bufs.animFrames);

    // 2. Procedural `.bk` grating mesh (NO voxels!) at z = -8.0, x in [-4..4], y in [0..4]
    //    using `discard_fragment()` on a dense 32x32 grid so `x < 0` is solid and `x > 0.5` is discarded,
    //    with a solid backdrop wall at z = -12.0 behind it!
    const grating = scene.createMesh({ mesh: Mesh.plane(8, 4, 32, 16), color: '#cccccc', roughness: 0.5 });
    grating.name = 'DiscardGrating';
    grating.position = [0, 2, -8];
    grating.rotation = [Math.PI * 0.5, 0, 0];
    grating.setShaderModule(`
        import mesh;
        pub fn fragment(v: mesh::Vertex, s: mesh::Surface) -> mesh::Surface {
            if (v.uv.x > 0.55) {
                discard_fragment();
            }
            return s;
        }
    `, 'grating_discard_test.bk');

    const backdrop = scene.createMesh({ mesh: Mesh.box(10, 6, 0.5), color: '#2255cc', roughness: 0.6 });
    backdrop.name = 'BackdropWall';
    backdrop.position = [0, 2, -12.5];

    scene.setCamera({
        fov: 55,
        near: 0.1,
        far: 100,
        position: [0, 5.0, 6.0],
        target: [0, 0.0, -2.0],
        up: [0, 1, 0],
    });
    for (let i = 0; i < 3; i++) { advanceTime(16); flush(); }

    // A hook's discard and carve are traced by hardware ray queries only.
    if (!scene.rayQuery) {
        skipTest('no hardware ray queries on this device');
    } else {
    // Shoot 4 test rays:
    //   Ray 0: straight down through carved cave mouth (0, 3, 0) -> MUST pass y=0 terrain and hit cave floor at y=-2 (dist = 5.0)!
    //   Ray 1: straight down onto uncarved terrain (6, 3, 0) -> MUST hit terrain at y=0 (dist = 3.0)!
    //   Ray 2: toward discarded half of grating (2.0, 2.0, -4.0) dir (0, 0, -1) -> MUST pass z=-8 grating and hit z=-12 backdrop (dist = 8.0)!
    //   Ray 3: toward solid half of grating (-2.0, 2.0, -4.0) dir (0, 0, -1) -> MUST stop at z=-8 grating (dist = 4.0)!
    const origins = new Float32Array([
        0, 3, 0,
        6, 3, 0,
        2, 2, -4,
        -2, 2, -4,
    ]);
    const dirs = new Float32Array([
        0, -1, 0,
        0, -1, 0,
        0, 0, -1,
        0, 0, -1,
    ]);

    const hits9 = new Float32Array(4 * 9);
    const nHits = scene.raycastBatch(origins, dirs, 20.0, hits9);
    const d0 = hits9[0], d1 = hits9[9], d2 = hits9[18], d3 = hits9[27];
    console.log('raycastBatch distances:', JSON.stringify({
        caveMouthDist: Number(d0.toFixed(3)),
        uncarvedTerrainDist: Number(d1.toFixed(3)),
        discardedGratingDist: Number(d2.toFixed(3)),
        solidGratingDist: Number(d3.toFixed(3)),
        nHits,
    }));
    assert(nHits === 4, `expected 4 hits, got ${nHits}`);
    assert(Math.abs(d0 - 5.0) < 0.15, `cave mouth ray should pass carved terrain and hit y=-2 floor (dist ~ 5.0), got ${d0}`);
    assert(Math.abs(d1 - 3.0) < 0.15, `uncarved terrain ray should hit y=0 (dist ~ 3.0), got ${d1}`);
    assert(Math.abs(d2 - 8.0) < 0.15, `discarded grating ray should pass z=-8 and hit backdrop z=-12 (dist ~ 8.0), got ${d2}`);
    assert(Math.abs(d3 - 4.0) < 0.15, `solid grating ray should hit z=-8 grating (dist ~ 4.0), got ${d3}`);

    // Also verify pure GPU-to-GPU scene.raycastTensor sees identical carved & discarded cutouts!
    const oT = bro.tensor.createTensor(4, 3); oT.upload(origins);
    const dT = bro.tensor.createTensor(4, 3); dT.upload(dirs);
    const obsT = scene.raycastTensor(oT, dT, 20.0);
    const obs = obsT.download();
    assert(Math.abs(obs[1] * 20.0 - 5.0) < 0.15, `raycastTensor cave mouth dist mismatch: ${obs[1] * 20.0}`);
    assert(Math.abs(obs[5] * 20.0 - 3.0) < 0.15, `raycastTensor uncarved terrain dist mismatch: ${obs[5] * 20.0}`);
    assert(Math.abs(obs[9] * 20.0 - 8.0) < 0.15, `raycastTensor discarded grating dist mismatch: ${obs[9] * 20.0}`);
    assert(Math.abs(obs[13] * 20.0 - 4.0) < 0.15, `raycastTensor solid grating dist mismatch: ${obs[13] * 20.0}`);

    console.log('PASS: test_rt_carved_discard_parity');
    }
}
