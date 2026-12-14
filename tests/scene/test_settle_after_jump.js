// perf.settle after the camera jumps waits for the shadow pages the new view
// needs, though the GPU names them only frames later (docs/headless.md
// "Settling a scene"). Verifies, after each of two jumps:
//   - settled, every page the view needs is resident, and no later frame draws one
//   - the settled picture is the one thirty frames on
const canvas = document.createElement('canvas');
canvas.setAttribute('width', '160');
canvas.setAttribute('height', '120');
document.body.appendChild(canvas);
flush();
const scn = canvas.getContext('scene');
if (!scn) missingGpuContext('scene');
else {
    scn.setDither(false);
    scn.setExposure({ mode: 'fixed', ev: 12 });
    const ground = scn.createMesh({ name: 'ground', data: Mesh.box(400, 1, 400), color: [0.5, 0.5, 0.5, 1] });
    ground.position = [0, -0.5, 0];
    for (let i = 0; i < 400; i++) {
        const post = scn.createMesh({ name: `post ${i}`, data: Mesh.box(0.4, 3, 0.4), color: [0.7, 0.4, 0.2, 1], castsShadow: true });
        post.position = [(i % 20 - 10) * 9, 1.5, (Math.floor(i / 20) - 10) * 9];
    }
    const sun = scn.createLight({ type: 'directional', castsShadow: true });
    sun.direction = [0.6, -0.6, 0.3];
    const stand = (x, z) => scn.setCamera({ mode: 'perspective', fov: 60, aspect: 4 / 3, near: 0.1, far: 500, position: [x, 2.5, z], target: [x + 6, 0, z + 6], up: [0, 1, 0] });
    stand(-80, -80);
    const first = perf.settle();
    assert(first.settled, `the first view settles (${JSON.stringify(first)})`);
    for (const [x, z] of [[60, 60], [10, -70]]) {
        stand(x, z);
        const s = perf.settle();
        assert(s.settled, `settled (${JSON.stringify(s)})`);
        const c = scn.cullStats();
        assert(c.shadowPagesNeeded > 0 && c.shadowPagesWanted === 0, `at ${x}, ${z} every page it needs is there: ${c.shadowPagesWanted} of ${c.shadowPagesNeeded} wanted`);
        const a = frameImage();
        let late = 0;
        for (let i = 0; i < 30; i++) { runFrames(1, { stepMs: 1000 / 60 }); late += scn.cullStats().shadowPagesDrawn; }
        const b = frameImage();
        let over = 0;
        for (let i = 0; i < a.data.length; i += 4) if (Math.max(Math.abs(a.data[i] - b.data[i]), Math.abs(a.data[i + 1] - b.data[i + 1]), Math.abs(a.data[i + 2] - b.data[i + 2])) > 24) over++;
        assert(late === 0, `no page comes after it settled (${late})`);
        assert(over < 0.002 * a.data.length / 4, `the settled picture is the one later on (${over} pixels differ)`);
    }
    console.log('PASS');
}
