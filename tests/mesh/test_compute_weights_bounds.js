// test_compute_weights_bounds.js — Verify bro.rigging.computeWeights (geodesic
// boneHeat on custom Skeleton.fromBones without manual inverseBind) and
// world-bounds transforms on Mesh.surfaceNets / Mesh.marchingCubes.

function sdCapsule(px, py, pz, ax, ay, az, bx, by, bz, r) {
    const pax = px - ax, pay = py - ay, paz = pz - az;
    const bax = bx - ax, bay = by - ay, baz = bz - az;
    const ba2 = bax * bax + bay * bay + baz * baz;
    const h = ba2 > 1e-12 ? Math.max(0, Math.min(1, (pax * bax + pay * bay + paz * baz) / ba2)) : 0;
    const dx = pax - bax * h, dy = pay - bay * h, dz = paz - baz * h;
    return Math.sqrt(dx * dx + dy * dy + dz * dz) - r;
}

// 1. World-bounds SurfaceNets + MarchingCubes on an anisotropic ellipsoid
{
    const gx = 36, gy = 28, gz = 28;
    const bounds = { min: [-2.0, 0.0, -1.2], max: [2.0, 2.0, 1.2] };
    const sx = (bounds.max[0] - bounds.min[0]) / (gx - 1);
    const sy = (bounds.max[1] - bounds.min[1]) / (gy - 1);
    const sz = (bounds.max[2] - bounds.min[2]) / (gz - 1);
    const field = new Float32Array(gx * gy * gz);
    for (let z = 0; z < gz; z++) {
        const wz = bounds.min[2] + z * sz;
        for (let y = 0; y < gy; y++) {
            const wy = bounds.min[1] + y * sy;
            for (let x = 0; x < gx; x++) {
                const wx = bounds.min[0] + x * sx;
                const ex = wx / 1.4, ey = (wy - 1.0) / 0.55, ez = wz / 0.75;
                field[z * gy * gx + y * gx + x] = ex * ex + ey * ey + ez * ez - 1.0;
            }
        }
    }

    const sn = Mesh.surfaceNets(field, gx, gy, gz, 0.0, bounds);
    assert(sn.vertexCount > 400, `surfaceNets produced ${sn.vertexCount} verts`);
    const bb = sn.bounds();
    assert(Math.abs(bb.minX - (-1.4)) < sx * 1.5, `sn minX=${bb.minX}`);
    assert(Math.abs(bb.maxX - 1.4) < sx * 1.5, `sn maxX=${bb.maxX}`);
    assert(Math.abs(bb.minY - 0.45) < sy * 1.5, `sn minY=${bb.minY}`);
    assert(Math.abs(bb.maxY - 1.55) < sy * 1.5, `sn maxY=${bb.maxY}`);
    assert(Math.abs(bb.minZ - (-0.75)) < sz * 1.5, `sn minZ=${bb.minZ}`);
    assert(Math.abs(bb.maxZ - 0.75) < sz * 1.5, `sn maxZ=${bb.maxZ}`);

    // Verify inverse-scale normal alignment on anisotropic bounds
    const pos = sn.positions;
    const nrm = sn.normals;
    let dotSum = 0;
    for (let i = 0; i < sn.vertexCount; i++) {
        const wx = pos[i * 3], wy = pos[i * 3 + 1], wz = pos[i * 3 + 2];
        let ax = wx / (1.4 * 1.4), ay = (wy - 1.0) / (0.55 * 0.55), az = wz / (0.75 * 0.75);
        const l = Math.hypot(ax, ay, az) || 1;
        dotSum += (ax / l) * nrm[i * 3] + (ay / l) * nrm[i * 3 + 1] + (az / l) * nrm[i * 3 + 2];
    }
    const avgDot = dotSum / sn.vertexCount;
    assert(avgDot > 0.95, `anisotropic surfaceNets normal alignment avgDot=${avgDot.toFixed(4)}`);

    // Scalar cellSize overload on marchingCubes
    const mc = Mesh.marchingCubes(field, gx, gy, gz, 0.0, 0.25);
    const mcBb = mc.bounds();
    assert(mc.vertexCount > 400, `marchingCubes produced ${mc.vertexCount} verts`);
    assert(mcBb.maxX < gx * 0.25 + 0.01 && mcBb.minX >= -0.01, `mc cellSize bounds maxX=${mcBb.maxX}`);
}

// 2. Folded U-limb mesh + bro.rigging.computeWeights + auto inverseBind
{
    const gx = 40, gy = 44, gz = 22;
    const bounds = { min: [-0.5, -0.1, -0.26], max: [0.5, 1.35, 0.26] };
    const sx = (bounds.max[0] - bounds.min[0]) / (gx - 1);
    const sy = (bounds.max[1] - bounds.min[1]) / (gy - 1);
    const sz = (bounds.max[2] - bounds.min[2]) / (gz - 1);
    const field = new Float32Array(gx * gy * gz);
    for (let z = 0; z < gz; z++) {
        const wz = bounds.min[2] + z * sz;
        for (let y = 0; y < gy; y++) {
            const wy = bounds.min[1] + y * sy;
            for (let x = 0; x < gx; x++) {
                const wx = bounds.min[0] + x * sx;
                const dL = sdCapsule(wx, wy, wz, -0.20, 0.12, 0, -0.20, 1.12, 0, 0.10);
                const dR = sdCapsule(wx, wy, wz,  0.20, 0.12, 0,  0.20, 1.12, 0, 0.10);
                const dB = sdCapsule(wx, wy, wz, -0.20, 1.12, 0,  0.20, 1.12, 0, 0.11);
                field[z * gy * gx + y * gx + x] = Math.min(dL, dR, dB);
            }
        }
    }

    const mesh = Mesh.surfaceNets(field, gx, gy, gz, 0.0, bounds);
    mesh.computeNormals();

    // Custom Skeleton without manual inverseBind
    const skel = bro.rigging.Skeleton.fromBones([
        { name: 'bridge',    parent: -1, localT: [ 0.00,  1.12, 0] },
        { name: 'left_hip',  parent:  0, localT: [-0.20,  0.00, 0] },
        { name: 'left_tip',  parent:  1, localT: [ 0.00, -0.95, 0] },
        { name: 'right_hip', parent:  0, localT: [ 0.20,  0.00, 0] },
        { name: 'right_tip', parent:  3, localT: [ 0.00, -0.95, 0] },
    ]);

    // Bind-pose skinning matrices must be identity thanks to auto inverseBind
    const mats = skel.bindPose().computeSkinningMatrices(skel);
    let maxIdErr = 0;
    for (let b = 0; b < skel.boneCount; b++) {
        for (let k = 0; k < 16; k++) {
            const want = (k % 5 === 0) ? 1 : 0;
            maxIdErr = Math.max(maxIdErr, Math.abs(mats[b * 16 + k] - want));
        }
    }
    assert(maxIdErr < 1e-5, `auto inverseBind identity err=${maxIdErr}`);

    const res = bro.rigging.computeWeights(mesh, skel, { method: 'boneHeat', smoothIterations: 2 });
    assert(res.methodUsed === 'boneHeat', `methodUsed=${res.methodUsed}`);
    const val = res.skin.validate(mesh);
    assert(val.clean === true, `skin validation clean=${JSON.stringify(val)}`);

    // Check cross-gap geodesic isolation
    const pos = mesh.positions;
    const bw = res.skin.boneWeights;
    const bi = res.skin.boneIndices;
    let checked = 0, maxRightBleed = 0, minLeftWeight = 1;
    for (let v = 0; v < mesh.vertexCount; v++) {
        const x = pos[v * 3], y = pos[v * 3 + 1];
        if (x < -0.08 && y < 0.45) {
            let wL = 0, wR = 0;
            for (let k = 0; k < 4; k++) {
                const idx = bi[v * 4 + k], w = bw[v * 4 + k];
                if (idx === 1 || idx === 2) wL += w;
                if (idx === 3 || idx === 4) wR += w;
            }
            maxRightBleed = Math.max(maxRightBleed, wR);
            minLeftWeight = Math.min(minLeftWeight, wL);
            checked++;
        }
    }
    assert(checked > 30, `checked=${checked}`);
    assert(maxRightBleed < 0.03, `cross-gap bleed=${maxRightBleed.toFixed(5)}`);
    assert(minLeftWeight > 0.90, `minLeftWeight=${minLeftWeight.toFixed(5)}`);

    // Convenience static SkinData.compute
    const skinDirect = bro.rigging.SkinData.compute(mesh, skel, { method: 'boneHeat' });
    assert(skinDirect.validate(mesh).clean === true, 'SkinData.compute clean');
}

console.log('PASS: test_compute_weights_bounds');
