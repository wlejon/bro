// A scene with a sky and no nodes is shown on the page: the sky is content by
// itself (PassEnvironment), and with it cleared the page shows through again.

const canvas = document.createElement('canvas');
canvas.style.cssText = 'position:absolute;left:0;top:0;width:100px;height:100px';
canvas.setAttribute('width', '100');
canvas.setAttribute('height', '100');
document.body.style.cssText = 'margin:0;background:#ff0000';
document.body.appendChild(canvas);
flush();

const scene = canvas.getContext('scene');
if (!scene) {
    missingGpuContext('scene');
} else {
    scene.createLight({ type: 'directional', direction: [0, -1, -0.3], color: [1, 1, 1], intensity: 5 });
    scene.setCamera({ fov: 60, near: 0.1, far: 1000, position: [0, 10, 0], target: [0, 60, -100], up: [0, 1, 0] });
    const page = () => { const p = getPixel(50, 50); return p.r > 250 && p.g < 5 && p.b < 5; };
    const drawn = () => { flush(); advanceTime(16); return page(); };

    assert(waitUntil(drawn), 'an empty scene lets the page through');
    scene.setAtmosphere({});
    assert(waitUntil(() => !drawn()), 'the atmosphere alone is shown');
    scene.setAtmosphere(null);
    assert(waitUntil(drawn), 'and the page again without it');
    scene.setStarfield({ starCount: 100, starSize: 2 });
    assert(waitUntil(() => !drawn()), 'a starfield alone covers the page');
}
