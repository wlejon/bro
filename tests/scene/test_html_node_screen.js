// A screen HtmlNode: a HUD element at a world point. It is drawn over the
// scene at the screen point its anchor projects to (its box's anchorX/anchorY
// fraction there), the same size in CSS px however far the point is, sharp
// (rastered at the device scale) and never through the scene's post. It
// fits its content when given no size, takes the scene's shared stylesheet,
// matches :hover under the pointer and takes the click where it shows
// content; its subtree is node.root, a live element.

const canvas = document.createElement('canvas');
canvas.style.cssText = 'position:absolute;left:0;top:0;width:400px;height:300px';
canvas.setAttribute('width', '400');
canvas.setAttribute('height', '300');
document.body.style.margin = '0';
document.body.appendChild(canvas);
flush();

const scene = canvas.getContext('scene');
if (!scene) {
    missingGpuContext('scene');
} else {
    scene.setCamera({ fov: 60, near: 0.1, far: 100, position: [0, 0, 5], target: [0, 0, 0], up: [0, 1, 0] });
    scene.setHtmlStyle('.tag { width: 60px; height: 20px; background: #ff0000; } .tag:hover { background: #00ff00; }');
    let downs = 0;
    canvas.addEventListener('mousedown', () => { downs++; });
    const settle = () => { for (let i = 0; i < 3; i++) { advanceTime(16); flush(); } };

    // Fitted to the 60x20 tag, its bottom-centre on the origin.
    const tag = scene.createHtmlNode({ screen: true, html: '<div class="tag"></div>', worldAnchor: [0, 0, 0], anchorX: 0.5, anchorY: 1 });
    settle();
    const at = (x, y, z) => { const p = scene.projectLocal(x, y, z); return [p.x, p.y]; };
    const red = (p) => p.r > 200 && p.g < 60 && p.b < 60;
    const green = (p) => p.g > 200 && p.r < 60 && p.b < 60;
    let [ox, oy] = at(0, 0, 0);
    assert(red(getPixel(ox, oy - 10)), 'the tag stands above its anchor');
    assert(red(getPixel(ox - 27, oy - 10)) && red(getPixel(ox + 27, oy - 10)), 'it is 60 px wide');
    assert(!red(getPixel(ox - 34, oy - 10)) && !red(getPixel(ox + 34, oy - 10)), 'and no wider (it fits its content)');
    assert(!red(getPixel(ox, oy + 4)), 'nothing below its anchor');

    // Twice as far, the same size on the page.
    scene.setCamera({ fov: 60, near: 0.1, far: 100, position: [0, 0, 10], target: [0, 0, 0], up: [0, 1, 0] });
    settle();
    [ox, oy] = at(0, 0, 0);
    assert(red(getPixel(ox - 27, oy - 10)) && !red(getPixel(ox - 34, oy - 10)), 'its size is in CSS px whatever the distance');

    // It follows its anchor the frame the anchor moves.
    tag.worldAnchor = [1, 0.5, 0];
    advanceTime(16); flush();
    const [mx, my] = at(1, 0.5, 0);
    assert(red(getPixel(mx, my - 10)) && !red(getPixel(ox, oy - 10)), 'it is where its anchor projects, at once');

    // node.root is live: a listener on its content hears the click, which
    // does not reach the canvas; beside it the canvas has it.
    let clicks = 0;
    tag.root.querySelector('.tag').addEventListener('click', () => { clicks++; });
    click(mx, my - 10); flush();
    assert(clicks === 1 && downs === 0, 'a click on the tag goes to the tag');
    click(mx + 60, my - 10); flush();
    assert(clicks === 1 && downs === 1, 'a click beside it reaches the canvas');

    // :hover under the pointer.
    mouseMove(mx, my - 10);
    settle();
    assert(green(getPixel(mx, my - 10)), ':hover matches the tag under the pointer');
    mouseMove(mx + 80, my + 60);
    settle();
    assert(red(getPixel(mx, my - 10)), 'and lets go when the pointer leaves');

    // A DOM edit through root rasters it again, and sizes it to the new content.
    tag.root.querySelector('.tag').style.width = '100px';
    settle();
    assert(red(getPixel(mx - 47, my - 10)) && red(getPixel(mx + 47, my - 10)), 'an edit through root fits again');

    // Content overflowing its root on both sides (a wide label centred under
    // a narrow card) is in the fitted box, which is centred on the overflow.
    const wide = scene.createHtmlNode({ screen: true, worldAnchor: [-1, -0.5, 0], anchorX: 0.5, anchorY: 0.5,
        html: '<div style="width:20px;height:20px;display:flex;justify-content:center"><div style="width:80px;height:10px;flex-shrink:0;background:#ff0000"></div></div>' });
    settle();
    const [wx, wy] = at(-1, -0.5, 0);
    assert(red(getPixel(wx - 37, wy - 5)) && red(getPixel(wx + 37, wy - 5)), 'overflow on both sides is drawn');
    assert(!red(getPixel(wx - 44, wy - 5)) && !red(getPixel(wx + 44, wy - 5)), 'and no more');
    wide.destroy();

    // Hidden, it is not drawn and takes no click.
    tag.visible = false;
    settle();
    assert(!red(getPixel(mx, my - 10)), 'a hidden node is not drawn');
    click(mx, my - 10); flush();
    assert(clicks === 1 && downs === 2, 'nor clicked');

    tag.destroy();
    console.log('html node screen: ok');
}
