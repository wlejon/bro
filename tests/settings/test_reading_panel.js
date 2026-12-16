// The Reading settings panel (system/settings/reading.html), driven by
// clicks: the Text tab's spacing button writes WCAG's text spacing, the
// Colours tab's swatches pick a forced palette, and the panel follows it.

const PANEL = 'settings/reading';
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
// `-- <dir>` saves the two tabs as pictures to look at.
const shots = typeof scriptArgs !== 'undefined' && scriptArgs.length ? scriptArgs[0] : '';
function shot(name) { if (shots) screenshot(shots + '/' + name); }

bro.settings.reset('text', { scope: 'both' });
bro.settings.reset('appearance', { scope: 'both' });
resize(1280, 800);
__bro.settingsUI.toggle();
__bro.settingsUI.show(PANEL);
assert(waitUntil(() => has('#tab-text')), 'the reading panel shows');
assert(has('#tab-colours') && has('#text-font'), 'its tabs and the font list');

clickOn('#text-spacing-preset');
assert(waitUntil(() => Number(bro.settings.get('text.lineHeight')) === 1.5), 'comfortable spacing: lines');
assert(Number(bro.settings.get('text.letterSpacing')) === 0.12 && Number(bro.settings.get('text.paragraphSpacing')) === 2,
       'comfortable spacing: letters and paragraphs');
shot('reading_text.png');

clickOn('#tab-colours');
clickOn('.swatch[data-palette=dark]');
assert(waitUntil(() => bro.settings.get('appearance.forcedColors') === 'dark'), 'the dark palette');
assert(matchMedia('(forced-colors: active)').matches, 'pages see forced colours');
shot('reading_colours.png');
clickOn('.swatch[data-palette=off]');
assert(waitUntil(() => bro.settings.get('appearance.forcedColors') === 'off'), "the app's colours back");

bro.settings.reset('text', { scope: 'both' });
bro.settings.reset('appearance', { scope: 'both' });
