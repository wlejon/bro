// The preferences fill the window and follow it when it resizes: the engine
// calls each system panel's window.__onResize (system/lib/panel-runtime.js
// PanelLayout.onResize), and the Audio panel's graphs size to the new column.

const PANEL = 'settings/audio';
function box(panel, selector) {
    const t = inspectOverlay(panel, selector);
    const pos = /absolute: \(([-\d.]+), ([-\d.]+)\)/.exec(t);
    const size = /full:\s+([\d.]+) x ([\d.]+)/.exec(t);
    return { x: Number(pos[1]), y: Number(pos[2]), w: Number(size[1]), h: Number(size[2]) };
}
function has(panel, selector) {
    try { inspectOverlay(panel, selector); return true; } catch (e) { return false; }
}

resize(1280, 720);
__bro.settingsUI.toggle();
__bro.settingsUI.show(PANEL);
assert(waitUntil(() => has(PANEL, '#tab-eq')), 'the audio panel shows');

// The whole window, below any menu bar.
let card = box('nav', '#card');
assert(card.x === 0 && card.w === 1280, 'the preferences span the window: ' + JSON.stringify(card));
assert(card.y + card.h === 720, 'down to its bottom: ' + JSON.stringify(card));

const before = box(PANEL, '#panel').w;
resize(1600, 900);
assert(waitUntil(() => box('nav', '#card').w === 1600), 'the shell follows the window');
card = box('nav', '#card');
assert(card.y + card.h === 900, 'and its height: ' + JSON.stringify(card));
assert(waitUntil(() => box(PANEL, '#panel').w > before), 'the panel follows it');

// A wide window centres a column instead of stretching the controls.
resize(3000, 1000);
assert(waitUntil(() => box(PANEL, '#panel').w > 2500), 'the panel spans the wide window');
assert(box(PANEL, '.tabs').w <= 1180, 'its column stays readable: ' + box(PANEL, '.tabs').w);

// A small window has no sidebar: the panel has its whole width, and a menu lists the panels.
resize(460, 720);
assert(waitUntil(() => box(PANEL, '#panel').w === 460), 'the panel takes a small window whole');
const menu = box('nav', '#navmenu');
assert(menu.y + menu.h <= box(PANEL, '#panel').y, 'under the menu of panels: ' + JSON.stringify(menu));
if (typeof scriptArgs !== 'undefined' && scriptArgs.length) screenshot(scriptArgs[0] + '/preferences-small.png');
resize(1280, 720);
assert(waitUntil(() => box(PANEL, '#panel').x === 220), 'and a wide one has the sidebar again');

__bro.settingsUI.toggle();
