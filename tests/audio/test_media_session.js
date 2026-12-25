// navigator.mediaSession: what the desktop's media controls are told, and what
// their buttons and keys do, with a page's handlers and without.
const wav = (seconds) => {
    const rate = 8000, n = seconds * rate, b = new DataView(new ArrayBuffer(44 + n * 2));
    const text = (at, s) => { for (let i = 0; i < s.length; i++) b.setUint8(at + i, s.charCodeAt(i)); };
    text(0, 'RIFF'); b.setUint32(4, 36 + n * 2, true); text(8, 'WAVEfmt '); b.setUint32(16, 16, true); b.setUint16(20, 1, true); b.setUint16(22, 1, true);
    b.setUint32(24, rate, true); b.setUint32(28, rate * 2, true); b.setUint16(32, 2, true); b.setUint16(34, 16, true); text(36, 'data'); b.setUint32(40, n * 2, true);
    for (let i = 0; i < n; i++) b.setInt16(44 + i * 2, 300 * Math.sin(i / 5), true);
    return URL.createObjectURL(new Blob([b.buffer], { type: 'audio/wav' }));
};
const throws = (f, what) => { let e = null; try { f(); } catch (x) { e = x; } assert(e instanceof TypeError, what + ' throws a TypeError: ' + e); };
const near = (a, b, m) => assert(Math.abs(a - b) < 0.3, `${m}: ${a}, not ${b}`);
const send = (...a) => { mediaCommand(...a); advanceTime(16); };
const ms = navigator.mediaSession;

// The interface.
assert(ms instanceof MediaSession && String(ms) === '[object MediaSession]' && ms === navigator.mediaSession, 'a MediaSession');
throws(() => new MediaSession(), 'making one');
assert(ms.metadata === null && ms.playbackState === 'none', 'nothing said yet');
throws(() => { ms.metadata = { title: 'x' }; }, 'a plain object as metadata');
throws(() => ms.setActionHandler('dance', () => {}), 'an unknown action');
throws(() => ms.setPositionState({ duration: 10, position: 11 }), 'a position past the end');
throws(() => ms.setPositionState({ position: 1 }), 'no duration');
throws(() => ms.setPositionState({ duration: 10, playbackRate: 0 }), 'a rate of 0');
throws(() => new MediaMetadata({ artwork: [{}] }), 'artwork without src');
ms.playbackState = 'loud'; assert(ms.playbackState === 'none', 'an unknown state is ignored');
{
    const m = new MediaMetadata({ title: 'T', artwork: [{ src: 'a.png', sizes: '96x96', type: 'image/png' }] });
    assert(m.artist === '' && m.artwork[0].src === new URL('a.png', document.baseURI).href && Object.isFrozen(m.artwork), 'metadata: ' + JSON.stringify(m.artwork));
}
advanceTime(16); assert(nowPlaying() === null, 'nothing plays, nothing is told');

// A short sound and a muted one take no media keys.
const click = new Audio(wav(1)); click.play(); advanceTime(16); assert(nowPlaying() === null, 'an effect is not something played'); click.pause();
const quiet = new Audio(wav(9)); quiet.muted = true; quiet.play(); advanceTime(16); assert(nowPlaying() === null, 'nor is one that is muted'); quiet.pause();

// A page that never heard of the API: the element, under the page's title.
document.title = 'The Page';
const song = new Audio(wav(30)); song.volume = 0; song.play(); advanceTime(16);
let now = nowPlaying();
assert(now && now.playing && now.title === 'The Page', 'the element is told: ' + JSON.stringify(now));
near(now.duration, 30, 'its length');
assert(now.actions.includes('playpause') && now.actions.includes('seekto') && !now.actions.includes('nexttrack'), 'what it can do: ' + now.actions);
let paused = 0; song.onpause = () => paused++;
send('playpause'); assert(song.paused && paused === 1 && !nowPlaying().playing, 'the key pauses it');
send('playpause'); assert(!song.paused && nowPlaying().playing, 'and plays it');
send('seekto', 12); near(song.currentTime, 12, 'seekto'); near(nowPlaying().position, 12, 'and the jump is told');
send('seekforward'); near(song.currentTime, 22, 'ten seconds on'); send('seekbackward', 4); near(song.currentTime, 18, 'four back');

// What the page says goes before.
const px = document.createElement('canvas'); px.width = px.height = 64; px.getContext('2d').fillRect(0, 0, 9, 9);
ms.metadata = new MediaMetadata({ title: 'Undertow', artist: 'Night Ferry', album: 'Tides', artwork: [{ src: 'small.png', sizes: '16x16' }, { src: px.toDataURL(), sizes: '32x32 64x64' }] });
advanceTime(16); now = nowPlaying();
assert(now.title === 'Undertow' && now.artist === 'Night Ferry' && now.album === 'Tides', 'metadata: ' + JSON.stringify(now));
assert(now.artwork && require('fs').readFileSync(now.artwork).length > 50, 'the largest picture, as a file: ' + now.artwork);
ms.metadata.title = 'Salt'; advanceTime(16); assert(nowPlaying().title === 'Salt', 'changed in place');

const got = []; const take = (d) => got.push(d);
for (const a of ['pause', 'nexttrack', 'seekto', 'seekforward']) ms.setActionHandler(a, take);
advanceTime(16); assert(nowPlaying().actions.includes('nexttrack'), 'a handler makes a button');
send('nexttrack'); send('pause'); send('seekto', 3); send('seekforward', 15); send('previoustrack');
assert(JSON.stringify(got) === '[{"action":"nexttrack"},{"action":"pause"},{"action":"seekto","seekTime":3,"fastSeek":false},{"action":"seekforward","seekOffset":15}]', 'handlers: ' + JSON.stringify(got));
assert(!song.paused && song.currentTime > 17, 'and the element is left to them');
ms.setActionHandler('pause', null); send('pause'); assert(song.paused, 'taken away, the element answers again');

// A position of the page's own runs on, and stops with it.
song.play(); ms.setPositionState({ duration: 200, position: 50 }); advanceTime(16); near(nowPlaying().position, 50, 'its position'); assert(nowPlaying().duration === 200, 'its length');
ms.setPositionState(); advanceTime(16); near(nowPlaying().duration, 30, 'taken back, the element\'s');

// The element gone, nothing is left; sound with no element (Web Audio) says so itself.
song.pause(); song.src = ''; song.load(); advanceTime(16); assert(nowPlaying() === null, 'gone: ' + JSON.stringify(nowPlaying()));
ms.playbackState = 'playing'; advanceTime(16); assert(nowPlaying().playing && nowPlaying().title === 'Salt', 'a declared state is enough');
ms.setActionHandler('pause', () => { ms.playbackState = 'paused'; }); send('playpause'); assert(!nowPlaying().playing, 'and the key reaches its handler');
ms.playbackState = 'none'; advanceTime(16); assert(nowPlaying() === null, 'over');
throws(() => mediaCommand('dance'), 'an unknown command');
