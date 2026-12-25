// A 3D scene nobody touches is not presented again and again: once its light
// has settled the window holds its frame, as it does a page's. Anything done
// to it shows at once, and a scene in which something moves by itself is never
// held.

const cv = document.createElement('canvas');
cv.setAttribute('width', '160');
cv.setAttribute('height', '120');
cv.style.cssText = 'position:absolute;left:0;top:0;width:160px;height:120px';
document.body.style.margin = '0';
document.body.style.background = '#000';
document.body.appendChild(cv);
flush();
const scn = cv.getContext('scene');

if (!scn) {
    missingGpuContext('scene');
} else {
    scn.setCamera({ fov: 40, near: 0.1, far: 20, position: [0, 0, 4], target: [0, 0, 0] });
    scn.setAmbient([0.5, 0.5, 0.5]);
    const light = scn.createLight({ type: 'directional', direction: [0, 0, -1], intensity: 2 });
    const quad = scn.createMesh({
        positions: new Float32Array([-1, -1, 0, 1, -1, 0, 1, 1, 0, -1, 1, 0]),
        normals: new Float32Array([0, 0, 1, 0, 0, 1, 0, 0, 1, 0, 0, 1]),
        indices: new Uint32Array([0, 1, 2, 0, 2, 3]),
        color: [0.8, 0.05, 0.05],
    });

    const middle = () => {
        const img = presentedImage(), k = devicePixelRatio;
        const i = (Math.round(60 * k) * img.width + Math.round(80 * k)) * 4;
        return [img.data[i], img.data[i + 1], img.data[i + 2]];
    };
    const settled = (what) => {
        for (let i = 0; i < 60; i++) if (runFrames(20, { stepMs: 16 }).presented === 0) return;
        assert(false, `${what}: the window holds the scene's frame`);
    };

    settled('a scene left alone');
    const red = middle();
    assert(red[0] > 100 && red[1] < 90, `the quad is on screen (${red})`);

    // What a script does to it shows, and it comes to rest again.
    const shows = (what, change, seen) => {
        change();
        const r = runFrames(6, { stepMs: 16 });
        assert(r.presented > 0, `${what}: presented`);
        settled(what);
        const px = middle();
        assert(seen(px), `${what}: on screen (${px})`);
    };
    shows('a colour', () => { quad.color = [0.05, 0.8, 0.05]; }, (p) => p[1] > 100 && p[0] < 90);
    const lit = middle()[1];
    shows('a light', () => { light.intensity = 0.2; }, (p) => p[1] < lit - 10);
    shows('a move', () => { quad.x = 5; }, (p) => p[1] < 60);
    shows('a move back', () => { quad.x = 0; }, (p) => p[1] > 60);
    shows('the camera', () => {
        scn.setCamera({ fov: 40, near: 0.1, far: 20, position: [9, 0, 4], target: [9, 0, 0] });
    }, (p) => p[1] < 60);
    scn.setCamera({ fov: 40, near: 0.1, far: 20, position: [0, 0, 4], target: [0, 0, 0] });
    settled('the camera back');

    // What moves by itself is never held.
    const keepsOn = (what) => {
        runFrames(400, { stepMs: 16 });
        const r = runFrames(20, { stepMs: 16 });
        assert(r.held === 0, `${what}: every frame presented (${r.held} held)`);
    };
    const tween = scn.createTween().to(quad, { position: [0.5, 0, 0] }, 60).start();
    keepsOn('a tween running');
    tween.stop();
    settled('the tween stopped');

    quad.setShader({
        module: `
module hook;
import mesh;
import scene;
pub fn fragment(v: mesh::Vertex, s: mesh::Surface) -> mesh::Surface {
    var out = s;
    out.base_color = vec3<f32>(0.5 + 0.5 * sin(scene::camera.wind_params.x), 0.2, 0.2);
    return out;
}`,
        file: 'still_pulse.bk',
    });
    keepsOn('a shader of its own');
    quad.clearShader();
    settled('the shader gone');
}
