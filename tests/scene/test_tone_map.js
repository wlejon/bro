// scene.setToneMap: the "agx" curve keeps greys grey and bleaches a bright
// colour toward white, where "aces" holds its channels apart; whiteBalance
// warms the picture for a light bluer than the working space's white and
// cools it for a redder one, and 0 leaves the frame alone; nightVision takes
// a dim colour to blue grey, a dim red to a warm grey, and leaves a bright
// one be.

const canvas = document.createElement('canvas');
canvas.setAttribute('width', '96');
canvas.setAttribute('height', '96');
document.body.appendChild(canvas);
flush();

const scene = canvas.getContext('scene');
if (!scene) {
    missingGpuContext('scene');
} else {
    scene.setDither(false);   // single pixels are read exactly
    scene.setCamera({ fov: 60, near: 0.1, far: 100, position: [0, 0, 5], target: [0, 0, 0], up: [0, 1, 0] });
    scene.createLight({ type: 'directional', intensity: 0 });
    const patch = (color, emissive) => scene.createMesh({ mesh: Mesh.box(2, 2, 0.1), color: [...color, 1], emissive });
    const center = () => {
        const img = scene.captureFrame(), i = (48 * img.width + 48) * 4;
        return [img.data[i], img.data[i + 1], img.data[i + 2]];
    };
    const spread = (c) => Math.max(...c) - Math.min(...c);

    const grey = patch([0.18, 0.18, 0.18], 1);
    scene.setToneMap({ mode: 'agx' });
    const mid = center();
    assert(spread(mid) <= 2, `agx keeps grey grey (${mid})`);
    assert(mid[0] > 70 && mid[0] < 150, `agx puts mid grey in the middle (${mid})`);

    const even = center();
    scene.setToneMap({ mode: 'agx', whiteBalance: 0 });
    assert(String(center()) === String(even), 'whiteBalance 0 changes nothing');
    scene.setToneMap({ mode: 'agx', whiteBalance: 10000 });
    const warm = center();
    assert(warm[0] > mid[0] + 5 && warm[2] < mid[2] - 5, `10000 K warms the picture (${mid} -> ${warm})`);
    scene.setToneMap({ mode: 'agx', whiteBalance: 3200 });
    const cool = center();
    assert(cool[0] < mid[0] - 5 && cool[2] > mid[2] + 5, `3200 K cools it (${mid} -> ${cool})`);
    grey.destroy();

    const dim = patch([0.07, 0.014, 0.007], 1);
    scene.setToneMap({ mode: 'agx' });
    const red = center();
    scene.setToneMap({ mode: 'agx', nightVision: 1 });
    const rods = center();
    assert(spread(red) > 60 && spread(rods) < 14 && rods[0] >= rods[2], `nightVision takes a dim red to a warm grey (${red} -> ${rods})`);
    assert(rods[0] + rods[1] + rods[2] < red[0] + red[1] + red[2], `and darkens it (${red} -> ${rods})`);
    scene.setToneMap({ mode: 'agx', nightVision: 0.7 });
    const part = center();
    assert(part[0] > part[1] && part[1] >= part[2], `and on the way there it is never mauve (${part})`);
    dim.destroy();
    const leaf = patch([0.05, 0.045, 0.012], 1);
    scene.setToneMap({ mode: 'agx', nightVision: 1 });
    const moonlit = center();
    assert(moonlit[2] > moonlit[0] + 5, `a dim yellow goes to blue grey (${moonlit})`);
    leaf.destroy();
    // A rusty thing the moon lights, its blue sent on with its red, is not taken for a firelit one.
    const rust = patch([0.16, 0.085, 0.03], 1);
    scene.setToneMap({ mode: 'agx', nightVision: 0 });
    const brown = center();
    scene.setToneMap({ mode: 'agx', nightVision: 0.7 });
    const greyed = center();
    assert(spread(greyed) < 0.4 * spread(brown), `nor does rust glow in the moonlight (${brown} -> ${greyed})`);
    assert(greyed[2] <= greyed[1] + 1, `nor go mauve (${greyed})`);
    rust.destroy();
    scene.setToneMap({ mode: 'agx', nightVision: 1 });
    const firelit = patch([0.35, 0.13, 0.03], 1), warm2 = center();
    assert(warm2[0] > warm2[2] + 20, `what a fire lights stays warm (${warm2})`);
    firelit.destroy();
    const lamp = patch([1, 0.3, 0.05], 6);
    const lit = center();
    scene.setToneMap({ mode: 'agx' });
    assert(String(lit) === String(center()), `and leaves a bright lamp its colour (${lit})`);
    lamp.destroy();

    patch([1, 0.25, 0.02], 12);
    scene.setToneMap({ mode: 'aces' });
    const hard = center();
    scene.setToneMap({ mode: 'agx' });
    const soft = center();
    assert(spread(soft) < spread(hard), `agx bleaches a bright orange further than aces (${hard} -> ${soft})`);
    assert(soft[0] >= soft[1] && soft[1] >= soft[2], `and keeps its hue's order (${soft})`);
}
