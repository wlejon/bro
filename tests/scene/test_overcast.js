// setAtmosphere's overcast: the sky goes grey and brightest overhead, what it lights goes grey with it, and the sky
// without it is as it was.

const canvas = document.createElement('canvas');
canvas.setAttribute('width', '64');
canvas.setAttribute('height', '64');
document.body.appendChild(canvas);
flush();
const scene = canvas.getContext('scene');
if (!scene) missingGpuContext('scene');
else run();

function run() {
    scene.setToneMap({ mode: 'linear', gamma: 1.0 });
    scene.setBounce(false);
    scene.createLight({ type: 'directional', direction: [0.3, -1, 0.2], intensity: 1, castsShadow: false });
    const floor = scene.createMesh({ mesh: Mesh.box(), scale: [20, 0.2, 20], position: [0, -1, 0], color: [1, 1, 1, 1], roughness: 1 });
    const read = (target, up = [0, 1, 0]) => {
        scene.setCamera({ eye: [0, 1, 0], target, up, fov: 10, near: 0.1, far: 100 });
        for (let i = 0; i < 3; i++) flush();
        const img = scene.captureFrame(), i = 4 * (img.width * 20 + 20);
        return [...img.data.slice(i, i + 3)];
    };
    const seen = (overcast) => {
        scene.setAtmosphere({ turbidity: 5, overcast });
        scene.setExposure({ mode: 'fixed', compensation: 0, ev: 0 });
        floor.visible = true;
        const up = read([0, 10, 0], [0, 0, -1]), low = read([0, 1.8, -10]);
        return { up, low };
    };
    const blue = ([r, , b]) => b / Math.max(r, 1), clear = seen(0), closed = seen(1), again = seen(0);
    console.log(JSON.stringify({ clear, closed, again }));
    assert(clear.up[2] > 4, 'there is a sky to see');
    assert(blue(clear.up) > 1.5, `a clear one is blue overhead: ${clear.up}`);
    assert(blue(closed.up) < 1.25 && blue(closed.low) < 1.25, `a closed one is grey: ${closed.up}, ${closed.low}`);
    assert(closed.up[1] > 1.2 * closed.low[1], `and brightest overhead: ${closed.up}, ${closed.low}`);
    assert(clear.up.every((v, i) => Math.abs(v - again.up[i]) <= 1), 'and open again, as it was');
    console.log('test_overcast: OK');
}
