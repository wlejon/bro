// A MeshNode's LOD levels may be shared geometry (`{ geometry, maxDist }`): two nodes draw the
// same two geometries, each the level its own distance asks for. An offset pixel only the big
// box covers proves which one drew.
const cv = document.createElement('canvas');
cv.setAttribute('width', '128');
cv.setAttribute('height', '128');
document.body.appendChild(cv);
flush();
const scn = cv.getContext('scene');
if (!scn) {
    missingGpuContext('scene');
} else {
    const alphaAt = (img, x, y) => img.data[(y * img.width + x) * 4 + 3];
    scn.setToneMap({ mode: 'linear', gamma: 1.0 });
    scn.createLight({ type: 'directional', direction: [0, 0, -1], color: [1, 1, 1], intensity: 2 });
    const big = scn.createGeometry(Mesh.box(2, 2, 2)), small = scn.createGeometry(Mesh.box(1, 1, 1));
    const make = (x) => {
        const n = scn.createMesh({ mesh: 'box', color: 'red' });
        n.setLodMeshes([{ geometry: big, maxDist: 15 }, { geometry: small, maxDist: 40 }]);
        n.setPosition(x, 0, 0);
        return n;
    };
    const near = make(0), far = make(100);
    assert(near.lodCount === 2 && far.lodCount === 2, 'both nodes have the chain');

    scn.setCamera({ fov: 60, near: 0.1, far: 200, position: [0, 0, 10], target: [0, 0, 0] });
    let img = scn.captureFrame();
    assert(near.lodLevel === 0 && far.lodLevel === 1, `levels by distance (got ${near.lodLevel}, ${far.lodLevel})`);
    assert(alphaAt(img, 64 + 20, 64) > 128, 'the big shared geometry covers the offset pixel');

    scn.setCamera({ fov: 60, near: 0.1, far: 200, position: [0, 0, 20], target: [0, 0, 0] });
    img = scn.captureFrame();
    assert(near.lodLevel === 1, `the small level from 20 away (got ${near.lodLevel})`);
    assert(alphaAt(img, 64, 64) > 128, 'the small shared geometry draws');
    assert(alphaAt(img, 64 + 8, 64) < 128, 'and it is the small one');

    let said = '';
    try { near.setLodMeshes([{ geometry: { id: 999999 }, maxDist: 5 }]); } catch (e) { said = String(e.message); }
    assert(/geometry/.test(said), `a geometry there is none of is refused (said: ${said})`);
}
