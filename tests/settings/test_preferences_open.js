// bro.settings.openPreferences(panel): an app's own way into the preferences,
// at the panel it names; what is no panel opens nothing.

const shown = () => __bro.settingsUI.isVisible();
const active = () => __bro.settingsUI.getActivePanel();

assert(bro.settings.openPreferences('nothing') === false && !shown(), 'no such panel: nothing opens');
assert(bro.settings.openPreferences('privacy') === true && shown(), 'the preferences open');
assert(active() === 'settings/privacy', 'at Privacy: ' + active());
assert(waitUntil(() => { try { inspectOverlay('settings/privacy', '#privacy-app'); return true; } catch (e) { return false; } }), 'which is drawn');
assert(bro.settings.openPreferences('audio') === true && shown() && active() === 'settings/audio', 'open already: only its panel changes');
__bro.settingsUI.toggle();
assert(!shown(), 'closed');
assert(bro.settings.openPreferences() === true && shown() && active() === 'settings/audio', 'without a name, where it was left');
__bro.settingsUI.toggle();
console.log('PASS');
