// The user's two layers (engine/settings.h SettingsScope): a profile every
// app shares, and this app's own over it. A headless run is an app with a
// file of its own. App code writes its own layer; the Preferences panels
// write 'auto' (this app's where it already sets the key, else the header's
// scope), and the header switches that scope.

assert(bro.settings.perApp === true, 'a run has a layer of its own');
bro.settings.reset(undefined, { scope: 'both' });
const K = 'graphics.picture.contrast';

assert(bro.settings.scopeOf(K) === 'default', 'nothing set: ' + bro.settings.scopeOf(K));
bro.settings.set(K, 1.4, { scope: 'all' });
assert(bro.settings.get(K) === 1.4 && bro.settings.scopeOf(K) === 'all', 'every app: ' + bro.settings.scopeOf(K));
bro.settings.set(K, 1.8);
assert(bro.settings.get(K) === 1.8 && bro.settings.scopeOf(K) === 'app', 'this app over it');
assert(JSON.stringify(bro.settings.getUser(K)) === JSON.stringify({ [K]: 1.8 }), 'its own layer: ' + JSON.stringify(bro.settings.getUser(K)));
assert(bro.settings.getUser(K, { scope: 'all' })[K] === 1.4, 'the profile kept beneath');

bro.settings.reset(K);
assert(bro.settings.get(K) === 1.4 && bro.settings.scopeOf(K) === 'all', "an app's reset hands back every app's");
bro.settings.reset(K, { scope: 'all' });
assert(bro.settings.get(K) === 1 && bro.settings.scopeOf(K) === 'default', 'and the profile reset: ' + bro.settings.get(K));

// The window's size, the bindings and an app's own keys are each app's.
bro.settings.set('graphics.width', 900, { scope: 'all' });
assert(bro.settings.scopeOf('graphics.width') === 'app', 'the window size is this app\'s');
bro.settings.set('game.difficulty', 'hard', { scope: 'all' });
assert(bro.settings.scopeOf('game.difficulty') === 'app', "an app's own key is its own");
bro.settings.reset('graphics.width');
bro.settings.reset('game');

// 'auto' follows the panel scope, and an app value already there.
__bro.settingsUI.setScope('all');
bro.settings.set('audio.stereo.width', 1.5, { scope: 'auto' });
assert(bro.settings.scopeOf('audio.stereo.width') === 'all', "auto with All apps: " + bro.settings.scopeOf('audio.stereo.width'));
__bro.settingsUI.setScope('app');
assert(__bro.settingsUI.getScope() === 'app', 'the scope reads back');
bro.settings.set('audio.stereo.width', 0.5, { scope: 'auto' });
assert(bro.settings.scopeOf('audio.stereo.width') === 'app', 'auto with This app');
__bro.settingsUI.setScope('all');
bro.settings.set('audio.stereo.width', 0.8, { scope: 'auto' });
assert(bro.settings.scopeOf('audio.stereo.width') === 'app' && bro.settings.getUser('audio.stereo.width', { scope: 'all' })['audio.stereo.width'] === 1.5,
       "auto keeps writing this app's where it sets the key");
bro.settings.reset('audio.stereo', { scope: 'both' });
assert(bro.settings.scopeOf('audio.stereo.width') === 'default', 'both forgotten');

let threw = false;
try { bro.settings.set(K, 1, { scope: 'everywhere' }); } catch (e) { threw = e instanceof TypeError; }
assert(threw, 'an unknown scope is a TypeError');

// The header's switch: only for an app with a layer of its own, and it sets
// the scope; the panels mark a key this app sets.
resize(1280, 800);
__bro.settingsUI.toggle();
__bro.settingsUI.show('settings/video');
function box(panel, selector) {
    const t = inspectOverlay(panel, selector);
    const pos = /absolute: \(([-\d.]+), ([-\d.]+)\)/.exec(t);
    const size = /full:\s+([\d.]+) x ([\d.]+)/.exec(t);
    return { x: Number(pos[1]) + Number(size[1]) / 2, y: Number(pos[2]) + Number(size[2]) / 2 };
}
assert(waitUntil(() => /display: block/.test(inspectOverlay('nav', '#scope', true))), 'the scope switch shows');
let b = box('nav', '#scope-app');
click(b.x, b.y);
assert(waitUntil(() => __bro.settingsUI.getScope() === 'app'), 'clicking This app sets it');
b = box('nav', '#scope-all');
click(b.x, b.y);
assert(waitUntil(() => __bro.settingsUI.getScope() === 'all'), 'and All apps');

__bro.settingsUI.toggle();
bro.settings.reset(undefined, { scope: 'both' });
console.log('PASS settings scopes');
