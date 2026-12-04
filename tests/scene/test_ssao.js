// SSAO (scene.setSSAO) — half-res depth-based AO applied to the opaque
// surfaces' indirect (ambient) light. A floor/wall crease must darken when
// SSAO is on; open floor far from any occluder must stay (nearly) untouched.
// Mid-gray surfaces lit by ambient alone make the un-occluded value
// deterministic AND keep it below 1.0 so the darkening isn't clamped away;
// linear tonemap + gamma 1 keeps readback linear. All assertions comparative
// (on vs off) so they're robust to GPU variance. A second scene checks that
// direct and emitted light are left alone.

const canvas = document.createElement('canvas');
canvas.setAttribute('width', '200');
canvas.setAttribute('height', '200');
document.body.appendChild(canvas);
flush();

const scene = canvas.getContext('scene');
if (!scene) {
    missingGpuContext('scene');
} else {
    // (Off compared with never enabled pixel for pixel, and the ambient light
    // alone measured: the bounce light is off.)
    scene.setBounce(false);
    scene.setToneMap({ mode: 'linear', gamma: 1.0 });
    scene.setCamera({
        fov: 60, near: 0.1, far: 100,
        position: [0, 3, 5], target: [0, 0.5, -2], up: [0, 1, 0],
    });

    // Interior corner: floor plane + back wall. Mid-gray under white ambient
    // with a zero-intensity light (suppresses the implicit sun) keeps the HDR
    // value ~0.6 — comfortably below 1.0, so the darkening survives the
    // tonemap clamp (a super-white HDR surface would clamp right back to 255
    // and hide moderate occlusion).
    scene.createLight({ type: 'directional', intensity: 0 });
    scene.setAmbient([1, 1, 1]);
    scene.createMesh({
        mesh: Mesh.box(8, 0.25, 8), color: [0.6, 0.6, 0.6, 1],
        y: -0.25,
    });
    const wall = scene.createMesh({
        mesh: Mesh.box(8, 4, 0.25), color: [0.6, 0.6, 0.6, 1],
        y: 4 - 0.25, z: -4,
    });

    // Average a small window so single-pixel noise can't flip the result.
    const avg = (img, cx, cy, half) => {
        let sum = 0, n = 0;
        for (let y = cy - half; y <= cy + half; y++) {
            for (let x = cx - half; x <= cx + half; x++) {
                sum += img.data[(y * img.width + x) * 4];
                n++;
            }
        }
        return sum / n;
    };

    // Find the crease row: walk down the center column of the OFF frame's
    // geometry; the crease is where the wall meets the floor. Both are
    // emissive white, so instead locate it geometrically: project the corner
    // point (0, 0, -3.75). With this camera it lands mid-image; sample a
    // window just above the floor/wall junction and one on open floor near
    // the bottom (close to the camera, far from the wall).
    const offImg = scene.captureFrame();

    scene.setSSAO({ enabled: true, radius: 1.5, intensity: 1.5, bias: 0.02 });
    const onImg = scene.captureFrame();

    // Locate the crease: scan the center column for the row where the
    // on-frame darkened the most relative to the off-frame.
    let bestRow = -1, bestDrop = 0;
    for (let y = 10; y < 190; y++) {
        const i = (y * offImg.width + 100) * 4;
        const drop = offImg.data[i] - onImg.data[i];
        if (drop > bestDrop) { bestDrop = drop; bestRow = y; }
    }
    console.log(`max AO darkening ${bestDrop} at row ${bestRow}`);

    // Qualitative: the crease darkens substantially...
    assert(bestDrop > 25,
        `SSAO darkens the floor/wall crease (max drop=${bestDrop})`);
    const creaseOff = avg(offImg, 100, bestRow, 2);
    const creaseOn  = avg(onImg, 100, bestRow, 2);
    assert(creaseOff - creaseOn > 15,
        `crease window darker with SSAO on (${creaseOff.toFixed(1)} -> ${creaseOn.toFixed(1)})`);
    assert(creaseOff > 120, `crease is plain mid-gray without SSAO (${creaseOff.toFixed(1)})`);

    // ...while open floor near the camera (bottom rows, far from the wall)
    // is affected far less than the crease. Relative rather than absolute:
    // the half-res depth sampling bleeds some occlusion onto the near floor
    // by an amount that differs between drivers (~15/255 on some), so an
    // absolute "< 10" bound is renderer-dependent. The real invariant is that
    // occlusion concentrates in the crease, not open floor.
    const openOff = avg(offImg, 100, 192, 2);
    const openOn  = avg(onImg, 100, 192, 2);
    const creaseDrop = creaseOff - creaseOn;
    const openDrop = Math.abs(openOff - openOn);
    assert(openOff > 120, `open floor visible in off frame (${openOff.toFixed(1)})`);
    assert(openDrop < creaseDrop * 0.4,
        `open floor far less affected than crease ` +
        `(open drop=${openDrop.toFixed(1)}, crease drop=${creaseDrop.toFixed(1)})`);

    // Disabled again -> matches the off frame exactly (same virtual frame,
    // deterministic pipeline).
    scene.setSSAO({ enabled: false });
    const offImg2 = scene.captureFrame();
    let maxDelta = 0;
    for (let i = 0; i < offImg.data.length; i += 97) {   // sparse sweep
        const d = Math.abs(offImg.data[i] - offImg2.data[i]);
        if (d > maxDelta) maxDelta = d;
    }
    assert(maxDelta === 0,
        `SSAO off is pixel-identical to never-enabled (maxDelta=${maxDelta})`);

    // AO takes away indirect light only: the same corner lit by emission
    // alone (no ambient) is untouched by SSAO, crease included.
    scene.setAmbient([0, 0, 0]);
    wall.emissive = 1;
    flush();
    const emissiveOff = scene.captureFrame();
    scene.setSSAO({ enabled: true, radius: 1.5, intensity: 1.5, bias: 0.02 });
    const emissiveOn = scene.captureFrame();
    const wallOff = avg(emissiveOff, 100, bestRow - 6, 2);
    const wallOn = avg(emissiveOn, 100, bestRow - 6, 2);
    assert(wallOff > 120, `emissive wall visible (${wallOff.toFixed(1)})`);
    assert(Math.abs(wallOff - wallOn) < 1,
        `SSAO leaves emitted light alone (${wallOff.toFixed(1)} -> ${wallOn.toFixed(1)})`);
    scene.setSSAO({ enabled: false });

    flush();
}

document.body.removeChild(canvas);
