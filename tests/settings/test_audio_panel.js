// The Audio settings panel (system/settings/audio.html), driven by clicks:
// its tabs and controls write the audio.* settings, solo and the hearing
// test act on the output, a part the app turns off shows as off, and resets
// ask first and can be undone.

const PANEL = 'settings/audio';

// The centre of a panel element, from inspectOverlay's box report.
function box(selector) {
    const t = inspectOverlay(PANEL, selector);
    const pos = /absolute: \(([-\d.]+), ([-\d.]+)\)/.exec(t);
    const size = /full:\s+([\d.]+) x ([\d.]+)/.exec(t);
    assert(pos && size, 'box of ' + selector);
    return { x: Number(pos[1]), y: Number(pos[2]), w: Number(size[1]), h: Number(size[2]) };
}
function centre(selector) { const b = box(selector); return [b.x + b.w / 2, b.y + b.h / 2]; }
function clickOn(selector) {
    const [x, y] = centre(selector);
    click(x, y);
    sleep(80);
}
function has(selector) {
    try { inspectOverlay(PANEL, selector); return true; } catch (e) { return false; }
}
function tab(id) {
    clickOn('#tab-' + id);
    assert(waitUntil(() => has('#tab-' + id + '.on')), id + ' tab shows');
}

bro.settings.reset('audio');
// Ctrl+, opens the settings in any app, menu bar or not (Cmd+, on macOS).
const PREF_MOD = process.platform === 'darwin' ? 0x0400 /* LGUI */ : 0x0040 /* LCTRL */;
keyDown(',', 0, PREF_MOD);
keyUp(',', 0, PREF_MOD);
assert(waitUntil(() => __bro.settingsUI.isVisible()), 'Ctrl+, opens the settings');
__bro.settingsUI.show(PANEL);
assert(waitUntil(() => has('#tab-volume.on')), 'the panel opens on Volume');

// Volume: the master mute, and solo, which is never saved.
clickOn('#pages .page.on .pill.tag.mute');
assert(waitUntil(() => bro.settings.get('audio.muted') === true), 'Mute sets audio.muted');
clickOn('#pages .page.on .pill.tag.mute');
assert(waitUntil(() => bro.settings.get('audio.muted') === false), 'Mute again clears it');
clickOn('#pages .page.on .pill.tag.solo');
assert(waitUntil(() => bro.audio.output.soloed() === 'music'), 'S solos the music');

// Footer: bypass.
clickOn('#bypass');
assert(waitUntil(() => bro.settings.get('audio.bypass') === true), 'Bypass sets audio.bypass');
clickOn('#bypass');
assert(waitUntil(() => bro.settings.get('audio.bypass') === false), 'and clears it');

// Equalizer: double-click empty ground adds a band.
tab('eq');
const eqBox = box('.page.on canvas');
const ax = eqBox.x + eqBox.w * 0.75, ay = eqBox.y + eqBox.h * 0.35;   // about 3 kHz, a few dB up
click(ax, ay);
click(ax, ay);
assert(waitUntil(() => {
    const bands = bro.settings.get('audio.eq.bands');
    return Array.isArray(bands) && bands.length === 1;
}), 'a double-click adds a band: ' + JSON.stringify(bro.settings.get('audio.eq.bands')));
const band = bro.settings.get('audio.eq.bands')[0];
assert(band.type === 'bell' && band.freq > 1000 && band.freq < 8000 && band.gain > 0,
       'the band sits where it was added: ' + JSON.stringify(band));

// The app keeps its own sound for the tone EQ: the group shows it off.
bro.audio.output.allow({ eq: false });
tab('volume');
tab('eq');
assert(waitUntil(() => has('.page.on .group.off')), 'eq off in this app shows');
bro.audio.output.allow(true);

// Dynamics: a strength sets both amounts.
tab('dynamics');
clickOn('.page.on .seg .pill:nth-child(3)');   // Strong
assert(waitUntil(() => Math.abs(bro.settings.get('audio.night.compress') - 0.85) < 1e-3 &&
                       Math.abs(bro.settings.get('audio.night.lift') - 0.8) < 1e-3), 'Strong sets compress and lift');

// Hearing: a click on the audiogram's 1 kHz column sets both ears there.
tab('hearing');
const ag = box('.page.on canvas');
const hz = bro.audio.output.hearingHz;
const span = Math.log2(hz[hz.length - 1] / hz[0]);
const x1k = ag.x + 34 + 10 + (ag.w - 14 - 34 - 20) * Math.log2(1000 / hz[0]) / span;
click(x1k, ag.y + ag.h * 0.8);
assert(waitUntil(() => {
    const l = bro.settings.get('audio.hearing.left'), r = bro.settings.get('audio.hearing.right');
    return Array.isArray(l) && l[3] > 6 && Array.isArray(r) && r[3] === l[3];
}), 'the audiogram sets 1 kHz in both ears: ' + JSON.stringify(bro.settings.get('audio.hearing.left')));
const lifted = bro.settings.get('audio.hearing.left')[3];

// Reset this tab asks first, then resets, and Undo puts it back.
clickOn('#reset-tab');
assert(waitUntil(() => has('#reset-tab-confirm')), 'reset asks first');
assert(bro.settings.get('audio.hearing.left')[3] === lifted, 'asking resets nothing');
clickOn('#reset-tab-confirm');
assert(waitUntil(() => (bro.settings.get('audio.hearing.left') || [])[3] === 0), 'confirmed, the hearing tab resets');
clickOn('.toast .btn');
assert(waitUntil(() => (bro.settings.get('audio.hearing.left') || [])[3] === lifted), 'Undo puts it back');

// The hearing test plays its tone in one ear and stops.
clickOn('#hearing-test-start');
assert(waitUntil(() => has('#hearing-test-heard')), 'the test runs');
assert(waitUntil(() => { const p = bro.audio.output.meters().out.peak; return p[0] > 2e-5 && p[1] < 1e-6; }),
       'its tone climbs in the left ear alone: ' + JSON.stringify(bro.audio.output.meters().out.peak));
clickOn('.page.on .btn.ghost:last-child');
assert(waitUntil(() => !has('#hearing-test-heard') || box('#hearing-test-heard').w === 0 || bro.audio.output.meters().out.peak[0] < 1e-6),
       'Stop ends it');

// Output: the limiter mode.
tab('output');
clickOn('.page.on .seg .pill:nth-child(2)');
assert(waitUntil(() => bro.settings.get('audio.limiter.mode') === 'lookahead'),
       'Ahead of time picks lookahead: ' + bro.settings.get('audio.limiter.mode'));

// Reset all, once confirmed.
clickOn('#reset-all');
assert(waitUntil(() => has('#reset-all-confirm')), 'reset all asks first');
clickOn('#reset-all-confirm');
assert(waitUntil(() => (bro.settings.get('audio.eq.bands') || []).length === 0), 'Reset all clears the band');

keyDown(',', 0, PREF_MOD);
keyUp(',', 0, PREF_MOD);
assert(waitUntil(() => !__bro.settingsUI.isVisible()), 'and closes them');
assert(waitUntil(() => bro.audio.output.soloed() === null), 'closing lets go of the solo');
bro.settings.reset('audio');
