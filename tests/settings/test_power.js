// The battery saver (engine/power_saver.h, Preferences > Power):
//   - off while on mains, or charged; on when the battery is low (by default
//     at 20% or less), on any battery, or always, as power.saver says
//   - while on: every app's frame rate held to power.saverFps, and the
//     costliest 3D effects off and resolution at 75% unless the viewer keeps them
//   - off again when the charger goes in

bro.settings.reset('power', { scope: 'both' });
bro.settings.set('power.saver', 'low');   // (headless starts it off)
const st = () => __bro.power.state();

__host.setPower({ state: 'mains' });
assert(!st().saver, 'off on mains');
__host.setPower({ state: 'battery', percent: 60 });
assert(!st().saver, 'off on a full enough battery');
__host.setPower({ state: 'battery', percent: 15 });
let s = st();
assert(s.saver && s.state === 'battery' && s.percent === 15, 'on when low (' + JSON.stringify(s) + ')');
assert(s.saverFps === 30, 'held to 30 fps (' + s.saverFps + ')');
assert(s.quality.ssao === 0 && s.quality.reflections === 0 && s.quality.resolution <= 0.75, 'effects trimmed (' + JSON.stringify(s.quality) + ')');

bro.settings.set('power.saverEffects', false);
s = st();
assert(s.saver && s.quality.ssao === -1 && s.quality.resolution === 1, 'effects kept when the viewer says (' + JSON.stringify(s.quality) + ')');
bro.settings.set('power.saverFps', 45);
assert(st().saverFps === 45, 'its rate as chosen');

bro.settings.set('power.lowPercent', 10);
assert(!st().saver, 'not low at 15% with low at 10%');
bro.settings.set('power.saver', 'battery');
assert(st().saver, 'on any battery when asked');
__host.setPower({ state: 'charging', percent: 15 });
assert(!st().saver, 'off once charging');
bro.settings.set('power.saver', 'always');
assert(st().saver, 'always');
bro.settings.set('power.saver', 'off');
assert(!st().saver && st().saverFps === 0, 'never');

__host.setPower(null);
bro.settings.reset('power', { scope: 'both' });
console.log('PASS');
