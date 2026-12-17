// Profiles (system/settings/profiles.html): the settings every app shares,
// saved under a name, used again, switched to by themselves when a gamepad
// connects and back when it goes, exported and imported as text. And the
// Preferences search: every panel's settings by their words, a match shown
// in its panel.

function boxIn(panel, selector) {
    const t = inspectOverlay(panel, selector);
    const pos = /absolute: \(([-\d.]+), ([-\d.]+)\)/.exec(t);
    const size = /full:\s+([\d.]+) x ([\d.]+)/.exec(t);
    assert(pos && size, 'box of ' + selector + ' in ' + panel);
    return { x: Number(pos[1]), y: Number(pos[2]), w: Number(size[1]), h: Number(size[2]) };
}
function hasIn(panel, selector) {
    try { inspectOverlay(panel, selector); return true; } catch (e) { return false; }
}
function clickIn(panel, selector) { const b = boxIn(panel, selector); click(b.x + b.w / 2, b.y + b.h / 2); sleep(80); }
function typeIn(panel, selector, text) {
    clickIn(panel, selector);
    textInput(text);
    sleep(80);
}
const shots = typeof scriptArgs !== 'undefined' && scriptArgs.length ? scriptArgs[0] : '';
const P = 'settings/profiles';

for (const k of ['profiles', 'text', 'graphics']) bro.settings.reset(k, { scope: 'both' });
resize(1280, 800);
__bro.settingsUI.toggle();
__bro.settingsUI.show(P);
assert(waitUntil(() => hasIn(P, '#profile-name')), 'the profiles panel shows');

// Save one, change the settings, save another, use the first again.
bro.settings.set('text.scale', 1.25, { scope: 'all' });
typeIn(P, '#profile-name', 'Desk');
clickIn(P, '#profile-save');
assert(waitUntil(() => { const s = bro.settings.get('profiles.saved'); return s && s.Desk; }), 'Desk saved');
assert(bro.settings.get('profiles.saved').Desk['text.scale'] == 1.25, 'Desk holds the text size');
bro.settings.set('text.scale', 2, { scope: 'all' });
bro.settings.set('graphics.comfort.flashes', 'strong', { scope: 'all' });
typeIn(P, '#profile-name', 'Couch');
clickIn(P, '#profile-save');
assert(waitUntil(() => bro.settings.get('profiles.saved').Couch), 'Couch saved');
assert(bro.settings.get('profiles.active') === 'Couch', 'Couch in use');
clickIn(P, '[data-profile="Desk"] .use');
assert(waitUntil(() => Number(bro.settings.get('text.scale')) === 1.25), 'using Desk puts its text size back');
assert(bro.settings.get('graphics.comfort.flashes') === 'off', "and what it doesn't set back to the default");
assert(bro.settings.get('profiles.active') === 'Desk', 'Desk in use');
if (shots) screenshot(shots + '/profiles.png');

// Couch when a gamepad connects; Desk again when it goes.
bro.settings.set('profiles.rules', [{ profile: 'Couch', kind: 'gamepad', match: '' }], { scope: 'all' });
const pad = gamepadConnect('Test Pad');
assert(waitUntil(() => bro.settings.get('profiles.active') === 'Couch'), 'a gamepad brings Couch');
assert(Number(bro.settings.get('text.scale')) === 2, "with Couch's text size");
gamepadDisconnect(pad);
assert(waitUntil(() => bro.settings.get('profiles.active') === 'Desk'), 'and Desk comes back when it goes');

// Export, then import into an empty list.
clickIn(P, '#tab-share');
clickIn(P, '#profile-export');
const exported = bro.settings.get('profiles.saved');
bro.settings.set('profiles.saved', {}, { scope: 'all' });
clickIn(P, '#profile-import');
assert(waitUntil(() => { const s = bro.settings.get('profiles.saved'); return s && s.Desk && s.Couch; }), 'import brings both back');
assert(JSON.stringify(bro.settings.get('profiles.saved').Desk) === JSON.stringify(exported.Desk), 'as they were');

// Search: the words of a setting in another panel; its result shows it.
const found = __bro.settingsUI.search('flash');
assert(found.some((r) => r.panel === 'settings/video' && /Flash/.test(r.text)), 'search finds flash reduction: ' + JSON.stringify(found));
assert(__bro.settingsUI.search('zzqx').length === 0, 'and nothing for nonsense');
typeIn('nav', '#search', 'letters');
assert(waitUntil(() => hasIn('nav', '.result')), 'results in the sidebar');
if (shots) screenshot(shots + '/search.png');
clickIn('nav', '.result');
assert(waitUntil(() => __bro.settingsUI.getActivePanel() === 'settings/reading'), 'a result shows its panel');
assert(waitUntil(() => hasIn('settings/reading', '.found')), 'with the match lit');

for (const k of ['profiles', 'text', 'graphics']) bro.settings.reset(k, { scope: 'both' });
