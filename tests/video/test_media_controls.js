// The controls of a <video controls>: play, the sliders, the sound, and the
// menu of the captions. (Silent: nothing with sound is loaded.)

const os = require('os');
const path = require('path');
const fs = require('fs');

document.body.style.margin = '0';
document.body.innerHTML = '<video id="v" controls style="position:absolute; left:0; top:0; width:640px; height:360px"></video>';
const v = document.getElementById('v');

const src = path.join(os.tmpdir(), `bro_media_controls_${Date.now()}.webm`);
const encoder = new VideoEncoder({ path: src, width: 64, height: 36, fps: 10, quality: 'realtime' });
const pixels = new Uint8Array(64 * 36 * 4).fill(90);
for (let i = 0; i < 40; i++) encoder.addFrameRGBA(pixels);
encoder.finish();

const english = v.addTextTrack('subtitles', 'English', 'en');
const french = v.addTextTrack('captions', '', 'fr');
v.addTextTrack('metadata', 'Marks');
english.addCue(new VTTCue(0, 4, 'Hello'));
v.src = src;
assert(waitUntil(() => v.readyState >= 2), 'it is loaded');
flush();
// The element gets its controls in a task, which a frame runs; a message posted
// now comes after it.
let there = false;
addEventListener('message', () => { there = true; }, { once: true });
postMessage('', '*');
assert(waitUntil(() => there), 'the controls are there');
flush();

// Where layout/media_controls.cpp has them, in a box of 640 by 360.
const bar = 340, play = 22, full = 618, captions = 582, volume = 528, mute = 474;
const at = (x, y) => { click(x, y); flush(); };

at(play, bar);
assert(!v.paused, 'play');
at(play, bar);
assert(v.paused, 'and pause');
at(300, 100);
assert(!v.paused, 'the picture does too');
at(300, 100);
assert(v.paused, 'and again');

at(290, bar);
assert(waitUntil(() => !v.seeking), 'the slider seeks');
assert(v.currentTime > 1 && v.currentTime < 3, `to about the middle: ${v.currentTime}`);

at(mute, bar);
assert(v.muted, 'the sound is off');
at(mute, bar);
assert(!v.muted, 'and on');
at(volume, bar);
assert(v.volume > 0.3 && v.volume < 0.7, `half as loud: ${v.volume}`);

// The menu: Off, English, fr; each row 28 high, above the bar.
const top = 360 - 40 - 4 - 3 * 28, row = (i) => top + 28 * i + 14;
at(captions, bar);
assert(v.paused, 'the menu does not play it');
at(500, row(1));
assert(english.mode === 'showing' && french.mode === 'hidden', `English: ${english.mode}, ${french.mode}`);
at(captions, bar);
at(500, row(2));
assert(english.mode === 'disabled' && french.mode === 'showing', 'French instead');
at(captions, bar);
at(500, row(0));
assert(french.mode === 'disabled', 'and none');
at(captions, bar);
at(300, 100);
assert(v.paused, 'a press beside the menu only closes it');

// A page's own listener may keep a press to itself.
const mine = (e) => e.preventDefault();
document.addEventListener('mousedown', mine, true);
document.addEventListener('click', mine, true);
at(play, bar);
assert(v.paused, 'the page has prevented it');
document.removeEventListener('mousedown', mine, true);
document.removeEventListener('click', mine, true);

// The keyboard: a press has given it focus, and so does Tab, without a tabindex.
assert(document.activeElement === v, 'a press focuses it');
v.blur();
keyDown('Tab'); keyUp('Tab');
assert(document.activeElement === v, 'Tab does');
const key = (name) => { keyDown(name); keyUp(name); flush(); };
key('Space');
assert(!v.paused, 'Space plays');
key('Space');
assert(v.paused, 'and pauses');
v.volume = 0.5;
key('ArrowUp');
assert(Math.abs(v.volume - 0.6) < 1e-6, `louder: ${v.volume}`);
key('ArrowLeft');
assert(waitUntil(() => !v.seeking && v.currentTime < 0.1), `back to the start: ${v.currentTime}`);

v.removeAttribute('controls');
advanceTime(50);
flush();
at(play, bar);
assert(v.paused, 'without `controls` nothing is there');
v.removeAttribute('src');
v.load();
v.remove();
try { fs.unlinkSync(src); } catch (e) { /* still open */ }
console.log('test_media_controls PASSED');
