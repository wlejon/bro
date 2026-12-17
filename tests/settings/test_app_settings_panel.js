// The app's own settings in Preferences (bro.settings.declare): a panel named
// after the app, first in the list once it declares one, with each setting
// drawn as its description asks, writing the app's own keys.

const PANEL = 'settings/app';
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

// Descriptions are checked as they are declared.
let threw = false;
try { bro.settings.declare('game.bad', { type: 'dial' }); } catch (e) { threw = e instanceof TypeError; }
assert(threw, 'an unknown type is a TypeError');
threw = false;
try { bro.settings.declare('game.bad', { type: 'choice' }); } catch (e) { threw = e instanceof TypeError; }
assert(threw, 'a choice needs options');

const names = () => __bro.settingsUI.getSettingsPanels().map((p) => p.name);
assert(names().indexOf(PANEL) < 0, 'no panel before the app declares a setting');

bro.settings.reset('game', { scope: 'both' });
bro.settings.declare('game.difficulty', { type: 'choice', label: 'Difficulty', options: [['easy', 'Easy'], ['normal', 'Normal'], ['hard', 'Hard']],
                                          default: 'normal', group: 'Play' });
bro.settings.declare('game.hints', { type: 'toggle', label: 'Hints', text: 'Show where to go next', default: true, group: 'Play' });
bro.settings.declare('game.fov', { type: 'slider', label: 'Field of view', min: 60, max: 110, step: 1, unit: '°', default: 80, group: 'Camera' });
bro.settings.declare('game.name', { type: 'text', label: 'Name', placeholder: 'Your name', default: '', tab: 'Profile' });
bro.settings.declare('game.cape', { type: 'color', label: 'Cape', default: '#aa3322', tab: 'Profile' });
assert(bro.settings.get('game.difficulty') === 'normal' && bro.settings.get('game.fov') === 80, 'the defaults are set');
const panels = __bro.settingsUI.getSettingsPanels();
assert(panels[0].name === PANEL, 'the app panel comes first: ' + names().join(','));
assert(panels[0].label === __bro.settingsUI.appName() || __bro.settingsUI.appName() === '', 'named after the app: ' + panels[0].label);

resize(1280, 800);
__bro.settingsUI.toggle();
__bro.settingsUI.show(PANEL);
assert(waitUntil(() => has('[data-key="game.difficulty"]')), 'the app panel shows its settings');
assert(has('#tab-app-0') && has('#tab-app-1'), 'a tab for each spec.tab');

clickOn('[data-key="game.difficulty"] .pill:nth-child(3)');
assert(waitUntil(() => bro.settings.get('game.difficulty') === 'hard'), 'a choice by its pills');
clickOn('[data-key="game.hints"] .switchbox');
assert(waitUntil(() => bro.settings.get('game.hints') === false), 'a toggle');
assert(bro.settings.scopeOf('game.difficulty') === 'app', "the app's own key, in its own layer");
if (shots) screenshot(shots + '/app_settings.png');

// Declared later, it shows too.
bro.settings.declare('game.speed', { type: 'slider', label: 'Game speed', min: 0.5, max: 2, step: 0.05, percent: true, default: 1, group: 'Play' });
assert(waitUntil(() => has('[data-key="game.speed"]')), 'a setting declared later appears');

clickOn('#tab-app-1');
assert(waitUntil(() => has('[data-key="game.cape"]')), 'the Profile tab');

bro.settings.reset('game', { scope: 'both' });
