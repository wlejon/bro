// Appearance (engine/viewer_style.h, system/settings/appearance.html): the
// viewer's accent reaches accent-color and AccentColor, a focus ring the page
// tried to hide is drawn anyway (the user origin's !important), animation
// speed scales CSS transitions (0: at once), and the panel's swatches,
// ring choice and speed buttons write the keys.

const PANEL = 'settings/appearance';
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
const shots = typeof scriptArgs !== 'undefined' && scriptArgs.length ? scriptArgs[0] : '';
function shot(name) { if (shots) screenshot(shots + '/' + name); }

bro.settings.reset('appearance', { scope: 'both' });
resize(1280, 800);

// ── The engine side, on the app's page ──
document.body.innerHTML =
    '<style>button { outline: none; transition: opacity 1000ms linear; } .sys { color: AccentColor; } ' +
    '.mine { accent-color: red; }</style>' +
    '<button id="b">x</button><input type="checkbox" id="c" checked><input type="checkbox" class="mine" id="m">' +
    '<span class="sys" id="s">a</span>';
flush();
const b = document.getElementById('b');
bro.settings.set('appearance.accent', '#ff8800');
flush();
assert(getComputedStyle(document.getElementById('c')).accentColor === 'rgb(255, 136, 0)', 'accent: a control left to the system');
assert(getComputedStyle(document.getElementById('m')).accentColor === 'rgb(255, 0, 0)', "accent: a page's own stays");
assert(getComputedStyle(document.getElementById('s')).color === 'rgb(255, 136, 0)', 'accent: AccentColor');

b.focus({ focusVisible: true });
flush();
assert(getComputedStyle(b).outlineStyle === 'none', "focus: the page's outline: none by default");
bro.settings.set('appearance.focusRing', 'strong');
flush();
let cs = getComputedStyle(b);
assert(cs.outlineStyle === 'solid' && cs.outlineWidth === '4px', 'focus: a thick ring over outline: none');
assert(cs.outlineColor === 'rgb(255, 136, 0)', 'focus: in the accent');
bro.settings.set('appearance.focusRing.color', '#ffd400');
flush();
assert(getComputedStyle(b).outlineColor === 'rgb(255, 212, 0)', 'focus: in its own colour');
bro.settings.set('appearance.focusRing', 'visible');
flush();
assert(getComputedStyle(b).outlineWidth === '2px', 'focus: always shown, thinner');
b.blur();
flush();
assert(getComputedStyle(b).outlineStyle === 'none', 'focus: only on what has focus');

bro.settings.set('appearance.animationSpeed', '2');
flush();
b.style.opacity = '0';
flush();
advanceTime(250);
flush();
const half = Number(getComputedStyle(b).opacity);
assert(Math.abs(half - 0.5) < 0.08, 'speed 2: a 1000 ms fade half done at 250 ms (' + half + ')');
bro.settings.set('appearance.animationSpeed', '0');
flush();
b.style.opacity = '1';
flush();
advanceTime(16);
flush();
assert(Number(getComputedStyle(b).opacity) === 1, 'speed off: at once');

// ── The panel ──
bro.settings.reset('appearance', { scope: 'both' });
__bro.settingsUI.toggle();
__bro.settingsUI.show(PANEL);
assert(waitUntil(() => has('#tab-accent')), 'the appearance panel shows');
clickOn('#accent .swatch[data-colour="#3fb950"]');
assert(waitUntil(() => bro.settings.get('appearance.accent') === '#3fb950'), 'a swatch picks the accent');
clickOn('#focus-ring .pill:nth-child(3)');
assert(waitUntil(() => bro.settings.get('appearance.focusRing') === 'strong'), 'the thick ring');
shot('appearance_accent.png');
clickOn('#tab-animation');
clickOn('[data-speed="0"]');
assert(waitUntil(() => Number(bro.settings.get('appearance.animationSpeed')) === 0), 'animations off');
shot('appearance_animation.png');

bro.settings.reset('appearance', { scope: 'both' });
__bro.settingsUI.toggle();
