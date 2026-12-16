// The Video settings panel (system/settings/video.html), driven by clicks:
// its tabs and controls write the graphics.* settings, a preset sets every
// quality choice, the colour test suggests a filter (taken with the filters
// set aside), and a part the app turns off shows as off.

const PANEL = 'settings/video';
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
function clickAt(x, y) { click(x, y); sleep(80); }
function clickOn(selector) { const b = box(selector); clickAt(b.x + b.w / 2, b.y + b.h / 2); }
// The n-th (from 1) pill of a segmented choice.
function pill(seg, n) { clickOn(seg + ' .pill:nth-child(' + n + ')'); }

bro.settings.reset('graphics');
resize(1280, 800);
__bro.settingsUI.toggle();
__bro.settingsUI.show(PANEL);
assert(waitUntil(() => has('#tab-display')), 'the video panel shows');
for (const t of ['display', 'quality', 'picture', 'comfort', 'performance']) assert(has('#tab-' + t), 'tab ' + t);

// Display: the background rate and the cap.
pill('#background-fps', 4);   // 15
assert(waitUntil(() => bro.settings.get('graphics.backgroundFps') === 15), 'background 15 fps');
pill('#cap', 3);              // 60
assert(waitUntil(() => bro.settings.get('graphics.maxFps') === 60), 'cap 60');

// Quality: a preset sets every choice; changing one makes it Custom.
clickOn('#tab-quality');
pill('#preset', 4);           // High
assert(waitUntil(() => bro.settings.get('graphics.quality.antialiasing') === 'taa'), 'High: temporal AA');
assert(bro.settings.get('graphics.quality.shadows') === 'high', 'High: shadows');
assert(bro.settings.get('graphics.quality.reflections') === 'on', 'High: reflections');
pill('#q-shadows', 1);        // App
assert(waitUntil(() => bro.settings.get('graphics.quality.shadows') === 'app'), 'one choice back to the app');
assert(waitUntil(() => has('#preset .pill.on:nth-child(6)')), 'shows as Custom');
pill('#preset', 1);           // App
assert(waitUntil(() => bro.settings.get('graphics.quality.antialiasing') === 'app'), 'App preset hands back');

// The app turns quality off: the groups say so.
bro.video.output.allow({ quality: false });
clickOn('#tab-comfort');
clickOn('#tab-quality');
assert(waitUntil(() => has('.group.off')), 'the quality groups show off in this app');
bro.video.output.allow(true);
clickOn('#tab-comfort');
clickOn('#tab-quality');
assert(waitUntil(() => !has('.group.off')), 'and on again');

// Picture: inversion and colour vision by clicks.
clickOn('#tab-picture');
clickOn('#pic-invert');
assert(waitUntil(() => bro.settings.get('graphics.picture.invert') === true), 'invert by click');
clickOn('#picture-on');
assert(waitUntil(() => bro.settings.get('graphics.picture.bypass') === true), 'the picture set aside');
clickOn('#picture-on');
clickOn('#pic-invert');
pill('#cv-mode', 3);          // Green-weak
assert(waitUntil(() => bro.settings.get('graphics.colorVision.mode') === 'deutan'), 'deutan by click');
pill('#cv-mode', 1);

// The colour test: red's faintest seen is the strongest pair, the others
// the faintest: a red correction is suggested. While it runs, the filters
// are set aside.
bro.settings.set('graphics.colorVision.mode', 'tritan');
resize(1280, 1600);   // (the test below the fold at 800)
assert(waitUntil(() => box('#cv-test').y + box('#cv-test').h < 1500), 'the colour test in view');
const t = box('#cv-test');
const cell = 52, gap = 12, rowH = cell / 2 + gap + 6;
function tile(row, col) { clickAt(t.x + col * (cell + gap) + gap / 2 + cell / 2, t.y + row * rowH + 3 + cell / 4); }
tile(0, 0);
assert(bro.video.output.policy().colorVision === false, 'the filters are set aside for the test');
tile(1, 5);
tile(2, 5);
assert(waitUntil(() => bro.video.output.policy().colorVision === true), 'the filters return once it is answered');
clickOn('#cv-use');
assert(waitUntil(() => bro.settings.get('graphics.colorVision.mode') === 'protan'), 'Use it sets the filter');
assert(bro.settings.get('graphics.colorVision.filter') === 'correct', 'as a correction');

// Comfort.
clickOn('#tab-comfort');
clickOn('#comfort-motion');
assert(waitUntil(() => bro.settings.get('graphics.comfort.reduceMotion') === true), 'reduce motion by click');

// Performance reads the frames.
clickOn('#tab-performance');
advanceTime(300);
assert(waitUntil(() => /fps/.test(inspectOverlay(PANEL, '#perf-fps'))), 'the rate shows');
assert(/allows-quality/.test(inspectOverlay(PANEL, '#allows-quality', true)) || has('#allows-quality'), 'the parts show');

__bro.settingsUI.toggle();
bro.settings.reset('graphics');
console.log('PASS video panel');
