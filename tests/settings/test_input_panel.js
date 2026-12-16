// The Input settings panel (system/settings/input.html), driven by clicks:
// its Keyboard, Mouse, Gamepad and Controls tabs write the input.* settings,
// and an action's "Press to toggle" adds it to input.actions.toggle.

const PANEL = 'settings/input';
function box(selector) {
    const t = inspectOverlay(PANEL, selector);
    const pos = /absolute: \(([-\d.]+), ([-\d.]+)\)/.exec(t);
    const size = /full:\s+([\d.]+) x ([\d.]+)/.exec(t);
    assert(pos && size, 'box of ' + selector);
    return { x: Number(pos[1]), y: Number(pos[2]), w: Number(size[1]), h: Number(size[2]) };
}
function has(selector) {
    try { inspectOverlay(PANEL, selector); return true; } catch (e) { return false; }
}
function clickOn(selector) { const b = box(selector); click(b.x + b.w / 2, b.y + b.h / 2); sleep(80); }
function pill(seg, n) { clickOn(seg + ' .pill:nth-child(' + n + ')'); }

bro.settings.reset('input', { scope: 'both' });
bro.settings.defineAction('jump', [' ']);
resize(1280, 800);
__bro.settingsUI.toggle();
__bro.settingsUI.show(PANEL);
assert(waitUntil(() => has('#tab-keyboard')), 'the input panel shows');
for (const t of ['keyboard', 'mouse', 'gamepad', 'controls']) assert(has('#tab-' + t), 'tab ' + t);

clickOn('#kb-sticky');
assert(waitUntil(() => bro.settings.get('input.keyboard.stickyKeys') === true), 'sticky keys on');
assert(has('#kb-try') && has('#kb-sticky-state'), 'a field to try it, and what sticky keys holds');

clickOn('#tab-mouse');
pill('#scroll-invert', 2);
assert(waitUntil(() => bro.settings.get('input.scroll.invert') === true), 'natural scrolling');

clickOn('#tab-gamepad');
pill('#pad-labels', 3);
assert(waitUntil(() => bro.settings.get('input.gamepad.labels') === 'playstation'), 'shape labels');
pill('#pad-swap-confirm', 2);
assert(waitUntil(() => bro.settings.get('input.gamepad.swapConfirm') === true), 'confirm on the right button');
assert(has('#pad-list'), 'the pads as they read now');

clickOn('#tab-controls');
assert(waitUntil(() => has('.tag[data-action="jump"]')), "the app's action is listed");
clickOn('.tag[data-action="jump"]');
assert(waitUntil(() => bro.settings.get('input.actions.toggle') === 'jump'), 'jump is toggled: ' + bro.settings.get('input.actions.toggle'));
assert(waitUntil(() => has('.tag.on[data-action="jump"]')), 'and shows lit');

// Last: once swapped, this script's left clicks arrive as right clicks, in
// the panel as everywhere.
clickOn('#tab-mouse');
pill('#mouse-swap', 2);
assert(waitUntil(() => bro.settings.get('input.mouse.swapButtons') === true), 'the right button is primary');

__bro.settingsUI.toggle();
bro.settings.reset('input', { scope: 'both' });
