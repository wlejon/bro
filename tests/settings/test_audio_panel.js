// The Audio settings panel (system/settings/audio.html), driven by clicks:
// its tabs, chips and equalizer graph write the audio.* settings, and a part
// the app turns off shows as off in this app.

const PANEL = 'settings/audio';

// The centre of a panel element, from inspectOverlay's box report.
function centre(selector) {
    const t = inspectOverlay(PANEL, selector);
    const pos = /absolute: \(([-\d.]+), ([-\d.]+)\)/.exec(t);
    const size = /full:\s+([\d.]+) x ([\d.]+)/.exec(t);
    assert(pos && size, 'box of ' + selector);
    return [Number(pos[1]) + Number(size[1]) / 2, Number(pos[2]) + Number(size[2]) / 2];
}
function clickOn(selector) {
    const [x, y] = centre(selector);
    click(x, y);
    sleep(80);
}

bro.settings.reset('audio');
// Ctrl+, opens the settings in any app, menu bar or not (Cmd+, on macOS).
const PREF_MOD = process.platform === 'darwin' ? 0x0400 /* LGUI */ : 0x0040 /* LCTRL */;
keyDown(',', 0, PREF_MOD);
keyUp(',', 0, PREF_MOD);
assert(waitUntil(() => __bro.settingsUI.isVisible()), 'Ctrl+, opens the settings');
__bro.settingsUI.show(PANEL);
function has(selector) {
    try { inspectOverlay(PANEL, selector); return true; } catch (e) { return false; }
}
assert(waitUntil(() => has('.atab.on')), 'the panel opens on a tab');

// Volume: the master mute chip.
clickOn('#pages .page.on .achip.mute');
assert(waitUntil(() => bro.settings.get('audio.muted') === true), 'Mute sets audio.muted');
clickOn('#pages .page.on .achip.mute');
assert(waitUntil(() => bro.settings.get('audio.muted') === false), 'Mute again clears it');

// Footer: bypass.
clickOn('#footer .achip');
assert(waitUntil(() => bro.settings.get('audio.bypass') === true), 'Bypass sets audio.bypass');
clickOn('#footer .achip');
assert(waitUntil(() => bro.settings.get('audio.bypass') === false), 'and clears it');

// Equalizer: double-click empty ground adds a band; the editor shows it.
clickOn('.atab:nth-child(2)');
assert(waitUntil(() => has('.page.on canvas')), 'Equalizer tab shows');
const [cx, cy] = centre('.page.on canvas');
click(cx + 60, cy - 30);
click(cx + 60, cy - 30);
assert(waitUntil(() => {
    const bands = bro.settings.get('audio.eq.bands');
    return Array.isArray(bands) && bands.length === 1;
}), 'a double-click adds a band: ' + JSON.stringify(bro.settings.get('audio.eq.bands')));
const band = bro.settings.get('audio.eq.bands')[0];
assert(band.type === 'bell' && band.freq > 1000 && band.freq < 8000 && band.gain > 0,
       'the band sits where it was added: ' + JSON.stringify(band));

// The app keeps its own sound for the tone EQ: the section says so.
bro.audio.output.allow({ eq: false });
clickOn('.atab:nth-child(1)');
clickOn('.atab:nth-child(2)');
assert(waitUntil(() => has('.page.on .section.blocked')), 'eq off in this app shows');
bro.audio.output.allow(true);

// Output: the limiter mode's dropdown opens over the panel and picks.
clickOn('.atab:nth-child(6)');
const [sx, sy] = centre('.page.on select');
click(sx, sy);
sleep(80);
click(sx, sy + 46);   // the second option, under the select
assert(waitUntil(() => bro.settings.get('audio.limiter.mode') === 'lookahead'),
       'the dropdown picks lookahead: ' + bro.settings.get('audio.limiter.mode'));

// Reset all.
clickOn('#reset-all');
assert(waitUntil(() => (bro.settings.get('audio.eq.bands') || []).length === 0), 'Reset all clears the band');

keyDown(',', 0, PREF_MOD);
keyUp(',', 0, PREF_MOD);
assert(waitUntil(() => !__bro.settingsUI.isVisible()), 'and closes them');
bro.settings.reset('audio');
