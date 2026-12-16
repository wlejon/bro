// The viewer's quality and comfort over a scene's own settings
// (scene/quality_override.h, built from graphics.quality.* and
// graphics.comfort.*): a choice replaces the app's while it is set, "app"
// hands it back, and an app that turns the part off draws as it set.

const canvas = document.createElement('canvas');
canvas.setAttribute('width', '160');
canvas.setAttribute('height', '160');
document.body.appendChild(canvas);
flush();

const scene = canvas.getContext('scene');
if (!scene) {
    missingGpuContext('scene');
} else {
    bro.settings.reset('graphics');
    scene.setBounce(false);
    scene.setToneMap({ mode: 'linear', gamma: 1.0 });
    scene.setCamera({ fov: 60, near: 0.1, far: 100, position: [0, 0, 6], target: [0, 0, 0], up: [0, 1, 0] });
    scene.createLight({ type: 'directional', intensity: 0 });
    scene.createMesh({ mesh: Mesh.box(1.4, 1.4, 0.05), color: [0.9, 0.9, 0.9, 1], emissive: 1, rz: 10 });
    scene.createMesh({ mesh: Mesh.box(4, 4, 0.05), color: [0.05, 0.05, 0.05, 1], emissive: 1, z: -0.5 });

    // Edge pixels between the two flat levels: antialiasing's work.
    const blended = (img) => {
        let n = 0;
        for (let i = 0; i < img.data.length; i += 4) if (img.data[i] > 40 && img.data[i] < 200) n++;
        return n;
    };
    const set = (k, v) => { bro.settings.set(k, v); advanceTime(16); };

    const plain = blended(scene.captureFrame());
    set('graphics.quality.antialiasing', 'fxaa');
    const fxaa = blended(scene.captureFrame());
    assert(fxaa > plain * 2 + 20, `the viewer's FXAA over an app without it (${plain} -> ${fxaa})`);

    set('graphics.quality.antialiasing', 'app');
    scene.setFXAA(true);
    assert(blended(scene.captureFrame()) > plain * 2 + 20, "the app's own FXAA, handed back");
    set('graphics.quality.antialiasing', 'off');
    const off = blended(scene.captureFrame());
    assert(off === plain, `the viewer turns the app's FXAA off (${off} vs ${plain})`);
    scene.setFXAA(false);

    set('graphics.quality.antialiasing', 'msaa4');
    assert(scene.msaa === 4, 'msaa4 reads back: ' + scene.msaa);
    assert(blended(scene.captureFrame()) > plain, 'multisampled');
    set('graphics.quality.antialiasing', 'taa');
    set('graphics.quality.upscale', 0.75);
    for (let i = 0; i < 4; i++) scene.captureFrame();
    assert(blended(scene.captureFrame()) > plain, 'temporal, upsampled');
    set('graphics.quality.antialiasing', 'app');

    set('graphics.quality.resolution', 0.5);
    assert(Math.abs(scene.renderScale - 0.5) < 1e-6, 'half resolution: ' + scene.renderScale);
    set('graphics.quality.resolution', 1);

    // Field of view: a perspective camera's half-height scaled.
    const p11 = () => scene.projectionMatrix[5];
    const base = p11();
    assert(Math.abs(base - 1 / Math.tan(Math.PI / 6)) < 1e-3, 'the app\'s 60 degrees: ' + base);
    set('graphics.comfort.fov', 1.5);
    scene.captureFrame();
    assert(Math.abs(p11() - base / 1.5) < 1e-3, `a wider view (${base} -> ${p11()})`);

    // The app turns the comfort part off: its own view again, the setting kept.
    bro.video.output.allow({ comfort: false });
    scene.captureFrame();
    assert(Math.abs(p11() - base) < 1e-3, 'comfort off for the app: ' + p11());
    assert(bro.settings.get('graphics.comfort.fov') === 1.5, 'kept');
    bro.video.output.allow(true);

    // Everything at once renders.
    set('graphics.quality.antialiasing', 'msaa8');
    set('graphics.quality.shadows', 'ultra');
    set('graphics.quality.ambientOcclusion', 'on');
    set('graphics.quality.reflections', 'on');
    set('graphics.quality.bounce', 'on');
    set('graphics.quality.rayTracing', false);
    set('graphics.quality.bloom', 2);
    set('graphics.quality.frameBudget', 16.7);
    const all = scene.captureFrame();
    assert(all && all.width === 160, 'every choice at once renders');

    bro.settings.reset('graphics');
    advanceTime(16);
    const again = blended(scene.captureFrame());
    assert(again === plain, `reset hands everything back (${again} vs ${plain})`);
    flush();
}

document.body.removeChild(canvas);
console.log('PASS video quality');
