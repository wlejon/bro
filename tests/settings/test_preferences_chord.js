// Ctrl+, (Cmd+, on macOS) opens and closes the Preferences, unless the page's
// keydown cancels the chord: an app with its own settings on it keeps it
// (input_keyboard.cpp isPreferencesChord).

const PREF_MOD = process.platform === 'darwin' ? 0x0400 /* LGUI */ : 0x0040 /* LCTRL */;
function chord() {
    keyDown(',', 0, PREF_MOD);
    keyUp(',', 0, PREF_MOD);
    flush();
}

let seen = 0;
const take = (e) => {
    if (e.key === ',' && (e.ctrlKey || e.metaKey)) { seen++; e.preventDefault(); }
};
document.addEventListener('keydown', take);
chord();
assert(seen === 1, 'the page sees the chord first');
sleep(100);
assert(!__bro.settingsUI.isVisible(), 'a cancelled chord leaves the Preferences shut');

document.removeEventListener('keydown', take);
chord();
assert(waitUntil(() => __bro.settingsUI.isVisible()), 'otherwise the chord opens the Preferences');
chord();
assert(waitUntil(() => !__bro.settingsUI.isVisible()), 'and closes them');
