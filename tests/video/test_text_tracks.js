// Text tracks as a page has them: a <track> and an added one, the WebVTT and
// SubRip readers, modes, and the events of cues while a film plays.

const os = require('os');
const path = require('path');
const fs = require('fs');

const dir = path.join(os.tmpdir(), 'bro_tracks_' + Date.now());
fs.mkdirSync(dir);
const file = (name) => path.join(dir, name).split('\\').join('/');
const W = 64, H = 48;
const enc = new VideoEncoder({ path: file('film.webm'), width: W, height: H, fps: 10, quality: 'realtime' });
const px = new Uint8Array(W * H * 4).fill(90);
for (let f = 0; f < 15; f++) enc.addFrameRGBA(px);
enc.finish();

const eq = (got, want, what) => assert(Object.is(got, want), `${what}: ${JSON.stringify(got)}, not ${JSON.stringify(want)}`);
const thrown = (fn) => { try { fn(); } catch (e) { return e.name; } return 'nothing'; };
const until = (pred, what) => assert(waitUntil(pred), what);

// A file's cues, by way of a <track>.
function read(name, text) {
    fs.writeFileSync(file(name), text);
    const v = document.createElement('video'), t = document.createElement('track');
    t.src = file(name);
    v.appendChild(t);
    let told = '';
    t.onload = () => { told = 'load'; };
    t.onerror = () => { told = 'error'; };
    t.track.mode = 'hidden';
    until(() => told, name + ' is read');
    return { v, t, told, cues: t.track.cues };
}

{
    const { t, told, cues } = read('a.vtt', `WEBVTT - a title

REGION
id:low width:40% lines:2 regionanchor:0%,100% viewportanchor:10%,90% scroll:up

STYLE
::cue(b) { color: red }

NOTE nothing to see

one
00:01.000 --> 00:02.500 align:start line:10%,center position:20%,line-left size:50%
Hello <b.big.red>bold</b> &amp; <v Ada Smith>she said</v>

01:00:00.001 --> 01:00:01.000 region:low
<i>two</i>
lines

00:00.500 --> 00:01.000 vertical:rl line:-2
first by its time

00:5.000 --> 00:06.000
no such time
`);
    eq(told, 'load', 'a.vtt');
    eq(t.readyState, HTMLTrackElement.LOADED, 'its state');
    eq(cues.length, 3, 'the cues that are right');
    eq(cues[0].text, 'first by its time', 'they are in order');
    eq(cues[0].vertical + cues[0].line + cues[0].snapToLines, 'rl-2true', 'settings of a line down');
    const one = cues.getCueById('one');
    eq([one.startTime, one.endTime, one.align, one.line, one.snapToLines, one.lineAlign, one.position, one.positionAlign, one.size].join(),
        '1,2.5,start,10,false,center,20,line-left,50', 'settings');
    const box = document.createElement('div');
    box.appendChild(one.getCueAsHTML());
    eq(box.innerHTML, 'Hello <b class="big red">bold</b> &amp; <span title="Ada Smith">she said</span>', 'as elements');
    const r = cues[2].region;
    eq([cues[2].startTime, r.id, r.width, r.lines, r.regionAnchorY, r.viewportAnchorX, r.scroll].join(), '3600.001,low,40,2,100,10,up', 'its region');
    eq(cues[2].text, '<i>two</i>\nlines', 'two lines');
}
{
    const { cues } = read('b.srt', `1\r\n00:00:01,250 --> 00:00:02,000\r\n<font color="#ff0000">Red</font> & <i>slanted</i>\r\n\r\n2\r\n00:00:03,000 --> 00:00:04,000\r\n{\\an8}Up there\r\n`);
    eq(cues.length, 2, 'SubRip');
    eq(cues[0].startTime + cues[0].id, '1.251', 'its times and numbers');
    eq(cues[0].getCueAsHTML().textContent, 'Red & slanted', 'its text');
    eq(cues[1].line, 0, 'the top');
}
eq(read('c.vtt', 'not a track').told, 'error', 'something else');

// Tracks a page makes.
{
    const v = document.createElement('video'), log = [];
    v.textTracks.onaddtrack = (e) => log.push('add ' + e.track.label);
    v.textTracks.onremovetrack = (e) => log.push('remove ' + e.track.label);
    const a = v.addTextTrack('captions', 'A', 'en'), b = v.addTextTrack('metadata', 'B');
    eq([a.kind, a.label, a.language, a.mode, v.textTracks.length].join(), 'captions,A,en,hidden,2', 'an added track');
    eq(thrown(() => v.addTextTrack('Captions')), 'TypeError', 'no such kind');
    const c = new VTTCue(2, 3, 'x'), d = new VTTCue(1, 3, 'y');
    a.addCue(c);
    a.addCue(d);
    assert(a.cues[0] === d && a.cues[1] === c && a.cues[2] === undefined, 'in order');
    d.startTime = 2.5;
    assert(a.cues[0] === c, 'and again when one changes');
    b.addCue(c);
    assert(c.track === b && a.cues.length === 1, 'it has moved');
    eq(thrown(() => a.removeCue(c)), 'NotFoundError', 'a cue of another');
    eq(thrown(() => { c.line = 'low'; }), 'TypeError', 'line');
    eq(thrown(() => { c.size = 101; }), 'IndexSizeError', 'size');
    eq(thrown(() => new TextTrackCue(0, 1, '')), 'TypeError', 'TextTrackCue');
    const list = a.cues;
    a.mode = 'disabled';
    eq(a.cues, null, 'disabled');
    a.mode = 'hidden';
    assert(a.cues === list, 'the same list');
    v.removeTextTrack(a);
    eq(thrown(() => v.removeTextTrack(a)), 'NotFoundError', 'twice');
    until(() => log.length === 3, 'they are told');
    eq(log.join(), 'add A,add B,remove A', 'in order');
}

// While it plays.
{
    const v = document.createElement('video');
    v.muted = true;
    document.body.appendChild(v);
    const t = document.createElement('track');
    t.default = true;
    t.src = 'data:text/vtt,' + encodeURIComponent('WEBVTT\n\n00:00.300 --> 00:00.700\nmiddle');
    v.appendChild(t);
    eq(v.textTracks.length, 1, 'at once');
    const own = v.addTextTrack('metadata'), log = [];
    const cue = (name, from, to) => {
        const c = new VTTCue(from, to, name);
        c.onenter = () => log.push('+' + name);
        c.onexit = () => log.push('-' + name);
        own.addCue(c);
        return c;
    };
    cue('a', 0, 0.4);
    cue('b', 0.4, 0.8);
    cue('blink', 0.9, 0.9);
    cue('end', 1, 60);
    let changes = 0, ready = 0;
    t.oncuechange = () => { changes++; };
    v.oncanplaythrough = () => { ready = t.readyState; };
    v.onended = () => log.push('ended');
    v.src = file('film.webm');
    until(() => ready, 'it can play');
    eq(ready, 2, 'with its track');
    eq(t.track.mode, 'showing', 'which was asked for');
    eq(own.activeCues.length, 0, 'none before it plays');
    v.play();
    until(() => v.ended, 'it plays');
    until(() => log.includes('ended'), 'and says so');
    eq(log.join(), '+a,-a,+b,-b,+blink,-blink,+end,ended', 'cues');
    eq(changes, 2, "the <track>'s");
    log.length = 0;
    const told = [];
    for (const type of ['seeking', 'timeupdate', 'seeked', 'ended']) v.addEventListener(type, () => told.push(type + '@' + v.currentTime));
    v.currentTime = 0.5;
    const heard = waitUntil(() => !v.seeking && log.length >= 2);
    assert(heard, `a seek: cues ${log}; the element ${told}; seeking ${v.seeking}, ended ${v.ended}, at ${v.currentTime} of ${v.duration}, ${own.mode}`);
    eq(log.slice().sort().join(), '+b,-end', 'what a seek tells');
    eq(own.activeCues[0].text + t.track.activeCues[0].text, 'bmiddle', 'the active ones');
    t.remove();
    eq(v.textTracks.length, 1, 'taken away');
    v.removeAttribute('src');
    v.load();
    v.remove();
}

try { fs.rmSync(dir, { recursive: true, force: true }); } catch (e) { /* the temp folder's */ }
console.log('PASS');
