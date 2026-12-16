// Regression tests for 3D scene fixes:
// - Destroying a screen HtmlNode prunes screenHtml_ so immediate click/pick cannot UAF
// - setHtmlStyle('') clears previously adopted stylesheets on HtmlNode
// - Hidden ancestor disables child LightNode illumination

const canvas = document.createElement('canvas');
canvas.style.cssText = 'position:absolute;left:0;top:0;width:240px;height:180px';
canvas.setAttribute('width', '240');
canvas.setAttribute('height', '180');
document.body.style.margin = '0';
document.body.appendChild(canvas);
flush();

const scene = canvas.getContext('scene');
if (!scene) {
    missingGpuContext('scene');
} else {
    const settle = () => { for (let i = 0; i < 3; i++) { advanceTime(16); flush(); } };

    scene.setCamera({ fov: 60, near: 0.1, far: 100, position: [0, 0, 5], target: [0, 0, 0], up: [0, 1, 0] });
    scene.setHtmlStyle('.pill { width: 80px; height: 40px; background: #ff0000; }');

    const node = scene.createHtmlNode({
        screen: true,
        html: '<div class="pill"></div>',
        worldAnchor: [0, 0, 0],
        anchorX: 0.5,
        anchorY: 0.5,
    });
    settle();

    const p = scene.projectLocal(0, 0, 0);
    const px1 = getPixel(p.x, p.y);
    assert(px1.r > 200 && px1.g < 60 && px1.b < 60, 'initial adopted style paints red pill: ' + JSON.stringify(px1));

    // 1. Clearing setHtmlStyle('') must remove the adopted stylesheet (no longer red).
    scene.setHtmlStyle('');
    settle();
    const px2 = getPixel(p.x, p.y);
    assert(!(px2.r > 200 && px2.g < 60 && px2.b < 60),
           'setHtmlStyle("") must clear adopted style: ' + JSON.stringify(px2));

    // Re-apply style, settle, destroy node, and IMMEDIATELY click without flushing first
    // (previously dereferenced freed HtmlNode* in screenHtml_).
    scene.setHtmlStyle('.pill { width: 80px; height: 40px; background: #ff0000; }');
    settle();
    let canvasClicks = 0;
    canvas.addEventListener('mousedown', () => { canvasClicks++; });
    node.destroy();
    click(p.x, p.y);
    flush();
    assert(canvasClicks === 1, 'click immediately after HtmlNode.destroy() reaches canvas safely');

    // 2. Hidden parent must suppress child LightNode illumination.
    const cv2 = document.createElement('canvas');
    cv2.setAttribute('width', '128');
    cv2.setAttribute('height', '128');
    document.body.appendChild(cv2);
    flush();
    const scn2 = cv2.getContext('scene');
    scn2.setCamera({ fov: 50, near: 0.1, far: 100, position: [0, 0, 2.2], target: [0, 0, 0] });
    scn2.createMesh({ mesh: 'sphere', radius: 0.6, color: '#ffffff', metallic: 0.0, roughness: 1.0 });
    const rig = scn2.createNode({ name: 'lightRig' });
    const light = scn2.createLight({ type: 'point', position: [0, 0, 2.2], color: [1, 1, 1], intensity: 20, range: 20 });
    rig.addChild(light);
    scn2.setToneMap({ mode: 'linear', gamma: 1.0 });
    scn2.setAmbient([0, 0, 0]);
    const avgRgb = (img) => {
        let s = 0;
        for (let i = 0; i < img.data.length; i += 4) s += (img.data[i] + img.data[i + 1] + img.data[i + 2]) / 3;
        return s / (img.data.length / 4);
    };
    const litLuma = avgRgb(scn2.captureFrame());
    rig.visible = false;
    const darkLuma = avgRgb(scn2.captureFrame());
    assert(litLuma > darkLuma + 5,
           'hiding parent of LightNode must disable light: lit=' + litLuma.toFixed(2) + ' dark=' + darkLuma.toFixed(2));
    document.body.removeChild(cv2);

    console.log('test_scene_regressions: OK');
}
