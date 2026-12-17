// Captions and sound indicators (engine/captions.h, system/captions.html):
//   - bro.audio.caption lines show in the overlay only when the viewer turns
//     captions on (bro.audio.captionsWanted), with speaker, and sounds
//     described unless the viewer leaves them out
//   - a placed caption knows its direction from the listener; a line goes
//     after its time, or at endCaption
//   - sound indicators point toward a world emitter that sounds
//   - the overlay never takes a click from the app under it

const has = (sel) => { try { inspectOverlay('captions', sel); return true; } catch (e) { return false; } };
const frame = () => { advanceTime(60); getPixel(0, 0); };

bro.settings.reset('captions', { scope: 'both' });
resize(800, 600);
document.body.style.margin = '0';
document.body.innerHTML = '<button id="b" style="position:absolute; left:0; right:0; bottom:0; height:200px">under</button>';
let clicks = 0;
document.getElementById('b').addEventListener('click', () => clicks++);
flush();

assert(bro.audio.captionsWanted === false, 'captions off by default');
const quiet = bro.audio.caption('Nobody reads this.', { speaker: 'Ann' });
assert(quiet > 0, 'an app captions whether shown or not');
frame();
assert(!has('.line'), 'nothing shows while captions are off');

bro.settings.set('captions.show', true);
assert(bro.audio.captionsWanted === true, 'captionsWanted follows the viewer');
assert(waitUntil(() => { frame(); return has('.line'); }), 'the line shows once captions are on');
assert(has('.speaker') && __bro.captions.state().lines.some((l) => l.speaker === 'Ann'), 'with its speaker');

const door = bro.audio.caption('door slams', { sound: true, position: [5, 0, 0], duration: 500 });
let st = __bro.captions.state();
const d = st.lines.find((l) => l.id === door);
assert(d && d.placed && d.sound, 'a placed sound line');
assert(Math.abs(d.yaw - 90) < 1 && Math.abs(d.distance - 5) < 0.01, 'to the right, 5 m off (yaw ' + d.yaw + ')');
assert(st.indicators.some((i) => i.label === 'door slams'), 'a placed sound marks its direction');
frame();
assert(has('.sound'), 'sounds described');
bro.settings.set('captions.sounds', false);
frame();
assert(!has('.sound'), 'or left out');
bro.settings.set('captions.sounds', true);

advanceTime(600);
st = __bro.captions.state();
assert(!st.lines.some((l) => l.id === door), 'a line goes after its time');
bro.audio.endCaption(quiet);
assert(!__bro.captions.state().lines.some((l) => l.id === quiet), 'or when the app ends it');

// Clicks pass through the overlay.
bro.audio.caption('A long line over the button, where a click lands.', { duration: 5000 });
frame();
click(400, 560);
flush();
assert(clicks === 1, 'a click under a caption reaches the app (' + clicks + ')');

// Sound indicators toward a world emitter.
bro.settings.set('captions.indicators', true);
const e = bro.audio.createEmitter({ material: 'steel', size: 0.5, position: [0, 0, 6] });
let found = null;
for (let i = 0; i < 40 && !found; i++) {
    e.excite('impact', 1.0);
    frame();
    found = __bro.captions.state().indicators.find((x) => x.label === 'steel');
}
assert(found, 'a sounding emitter shows as an indicator');
assert(Math.abs(Math.abs(found.yaw) - 180) < 2, 'behind the listener (yaw ' + (found && found.yaw) + ')');
assert(waitUntil(() => { frame(); return has('.ind'); }), 'drawn at the screen edge');
if (typeof scriptArgs !== 'undefined' && scriptArgs.length) screenshot(scriptArgs[0] + '/captions.png');
e.destroy();

bro.settings.reset('captions', { scope: 'both' });
console.log('PASS');
