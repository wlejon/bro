// A preferences reset asks first, and Undo puts back what the user had set
// (system/lib/panel-controls.js resetButton), here on the Video panel.

const PANEL = 'settings/video';
function has(selector) {
    try { inspectOverlay(PANEL, selector); return true; } catch (e) { return false; }
}
function clickOn(selector) {
    const t = inspectOverlay(PANEL, selector);
    const pos = /absolute: \(([-\d.]+), ([-\d.]+)\)/.exec(t);
    const size = /full:\s+([\d.]+) x ([\d.]+)/.exec(t);
    assert(pos && size, 'box of ' + selector);
    click(Number(pos[1]) + Number(size[1]) / 2, Number(pos[2]) + Number(size[2]) / 2);
    sleep(80);
}

bro.settings.reset('graphics');
bro.settings.set('graphics.maxFps', 60);
bro.settings.set('graphics.picture.contrast', 1.4);
__bro.settingsUI.toggle();
__bro.settingsUI.show(PANEL);
assert(waitUntil(() => has('#reset-video')), 'the video panel shows its reset');

// The first click only asks.
clickOn('#reset-video');
assert(waitUntil(() => has('#reset-video-confirm')), 'reset asks first');
assert(bro.settings.get('graphics.maxFps') === 60, 'nothing reset by asking');

// Confirmed: reset, with an Undo that puts the cap and the picture back.
clickOn('#reset-video-confirm');
assert(waitUntil(() => bro.settings.get('graphics.maxFps') === 0), 'reset once confirmed');
assert(bro.settings.get('graphics.picture.contrast') === 1, 'the picture too');
assert(waitUntil(() => has('.toast .btn')), 'an Undo is offered');
clickOn('.toast .btn');
assert(waitUntil(() => bro.settings.get('graphics.maxFps') === 60), 'Undo puts the cap back');
assert(bro.settings.get('graphics.picture.contrast') === 1.4, 'and the picture');

__bro.settingsUI.toggle();
bro.settings.reset('graphics');
