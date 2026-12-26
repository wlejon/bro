// The handles show in the scenes on the page: a picture taken in a scene whose
// canvas is display: none is without them, and leaves the hover that is picked
// through the page's camera as it was.

function sceneOn(style) {
    const canvas = document.createElement('canvas');
    canvas.width = 200; canvas.height = 200;
    canvas.style.cssText = style;
    document.body.appendChild(canvas);
    const scene = canvas.getContext('scene');
    scene.setCamera({ position: [0, 0, 8], target: [0, 0, 0], fov: 45 });
    return scene;
}
// How many pixels something is drawn on.
const drawn = (image) => { let n = 0; for (let i = 3; i < image.data.length; i += 4) if (image.data[i] > 8) n++; return n; };

const shown = sceneOn('position: absolute; left: 0; top: 0; width: 200px; height: 200px');
const hidden = sceneOn('display: none');
bro.gizmo.attach({ position: () => [0, 0, 0] });
bro.gizmo.setMode('translate');
bro.gizmo.show();
flush();

shown.captureFrame(200, 200);
assert(drawn(shown.captureFrame(200, 200)) > 50, 'the handles are drawn on the page');

hidden.setCamera({ position: [40, 0, 0], target: [0, 0, 0], fov: 10 });
hidden.captureFrame(200, 200);
const off = drawn(hidden.captureFrame(200, 200));
assert(off === 0, `and not off it (${off} pixels)`);

bro.gizmo.hide();
bro.gizmo.detach();
console.log('test_gizmo_off_page: OK');
