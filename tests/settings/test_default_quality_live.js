// An app's own default for the video output is what the scene renders with from then on, and the viewer's choice stands over it.
const q = () => __bro.power.state().quality;
const before = q().resolution;
bro.settings.setDefault('graphics.quality.resolution', 0.5);
bro.settings.setDefault('graphics.quality.ambientOcclusion', 'off');
assert(q().resolution === 0.5 && q().ssao === 0, 'a default takes effect at once (' + JSON.stringify(q()) + ')');
bro.settings.set('graphics.quality.resolution', 1);
bro.settings.setDefault('graphics.quality.resolution', 0.25);
assert(q().resolution === 1, 'the viewer\'s choice stays (' + JSON.stringify(q()) + ')');
bro.settings.reset('graphics.quality');
assert(q().resolution === 0.25, 'reset gives the app\'s default (' + JSON.stringify(q()) + ')');
bro.settings.setDefault('graphics.quality.resolution', before);
bro.settings.setDefault('graphics.quality.ambientOcclusion', 'app');
console.log('PASS');
