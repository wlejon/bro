// <audio> and `new Audio()` as pages use them: files of sound alone, played
// in the document or out of it, from paths and from blob: and data: URLs.
const fs = require('fs');
const file = '../audio/fixtures/quiet_loud.';
const heard = (a) => { const l = []; for (const t of ['loadstart', 'loadedmetadata', 'canplaythrough', 'play', 'playing', 'pause', 'ended', 'error']) a.addEventListener(t, () => l.push(t)); return l; };
const until = (p, m) => assert(waitUntil(p), m());

// Out of the document: it opens, says how long it is, plays to its end and says so.
for (const ext of ['mp3', 'flac', 'ogg']) {
    const a = new Audio(file + ext), log = heard(a);
    until(() => a.readyState === 4 && log.includes('canplaythrough'), () => ext + ' loads: ' + log + ' ' + a.error?.message);
    assert(a.duration > 0.2, ext + ' has a length: ' + a.duration);
    a.currentTime = a.duration - 0.2;
    a.play();
    assert(!a.paused, 'plays');
    until(() => log.includes('ended'), () => ext + ' ends: ' + log + ' at ' + a.currentTime);
    assert(log.join() === 'loadstart,loadedmetadata,canplaythrough,play,playing,pause,ended', ext + ': ' + log);
    assert(a.ended && a.paused, 'over, it is paused');
    a.play();
    assert(a.currentTime < 0.1 && !a.paused, 'played again, it starts again: ' + a.currentTime);
    a.pause();
}

// Without controls it has no box, where any other element would have one.
{
    const g = document.createElement('div'); g.style.display = 'grid'; const a = new Audio(file + 'mp3'); g.append(a); document.getElementById('root').append(g); flush();
    assert(getComputedStyle(a).display === 'none' && g.getBoundingClientRect().height === 0, 'no box: ' + g.getBoundingClientRect().height); g.remove();
}

// What is set before there is a source is kept.
{
    const a = new Audio(); a.volume = 0.25; a.playbackRate = 1.5; a.muted = true; a.src = file + 'mp3';
    assert(a.volume === 0.25 && a.playbackRate === 1.5 && a.muted, `kept: ${a.volume} ${a.playbackRate} ${a.muted}`);
}

// The on… properties, for these events as for the rest.
{
    const a = document.createElement('audio'); let secs = 0; a.onloadedmetadata = () => { secs = a.duration; }; a.src = file + 'mp3';
    until(() => secs > 0.2, () => 'onloadedmetadata is called');
    const el = document.createElement('div'); let n = 0; for (const t of ['drop', 'paste', 'pointerenter', 'transitionend', 'toggle']) { el['on' + t] = () => n++; el.dispatchEvent(new Event(t)); }
    assert(n === 5 && !('ontouchstart' in el), 'called: ' + n);
}

// A page's own bytes.
{
    const bytes = fs.readFileSync(file + 'mp3'), url = URL.createObjectURL(new Blob([bytes], { type: 'audio/mpeg' }));
    const a = new Audio(url), log = heard(a);
    until(() => log.includes('loadedmetadata'), () => 'blob: ' + log + a.error?.message); assert(a.duration > 0.2, 'a blob: is played');
    URL.revokeObjectURL(url); a.play(); until(() => a.currentTime > 0.05, () => 'and goes on when its URL is revoked');
    a.pause();
    const d = new Audio('data:audio/mpeg;base64,' + bytes.toString('base64')); assert(d.duration > 0.2, 'a data: too');
    const gone = new Audio(url), l = heard(gone); until(() => l.includes('error'), () => 'a revoked one is an error: ' + l); assert(gone.error.code === 4, 'code');
}

// In markup: src, setAttribute, the first <source> of a type that is played, autoplay.
{
    const root = document.getElementById('root');
    root.innerHTML = `<audio id="a" src="${file}ogg"></audio><audio id="b"><source src="x.nope" type="audio/x-nope"><source src="${file}mp3" type="audio/mpeg"></audio><audio id="c" autoplay loop src="${file}flac"></audio>`;
    flush();
    const [a, b, c] = ['a', 'b', 'c'].map((i) => document.getElementById(i));
    until(() => a.readyState === 4 && b.readyState === 4, () => `markup loads: ${a.readyState} ${b.readyState}`);
    assert(b.currentSrc.endsWith('.mp3'), 'the source it can play: ' + b.currentSrc);
    a.setAttribute('src', file + 'mp3'); assert(a.currentSrc.endsWith('.mp3'), 'setAttribute loads');
    until(() => !c.paused && c.currentTime > 0.05, () => 'autoplay plays: ' + c.paused);
    const log = heard(c); c.remove(); until(() => log.includes('pause'), () => 'taken out of the document, it stops: ' + log); assert(c.paused, 'paused');
}

// In a Web Audio graph: heard as far as it is connected, at the gains on the way.
{
    const a = new Audio(file + 'mp3'), ac = new AudioContext(), src = ac.createMediaElementSource(a);
    assert(src instanceof MediaElementAudioSourceNode && src instanceof AudioNode && src.numberOfInputs === 0, 'a source node');
    let again; try { ac.createMediaElementSource(a); } catch (e) { again = e.name; } assert(again === 'InvalidStateError', 'one node for an element: ' + again);
    let wrong; try { ac.createMediaElementSource({}); } catch (e) { wrong = e.name; } assert(wrong === 'TypeError', 'and only for one: ' + wrong);
    const gain = ac.createGain(), an = ac.createAnalyser(); an.fftSize = 2048; const wave = new Float32Array(2048);
    const loud = () => { an.getFloatTimeDomainData(wave); return Math.max(...wave.map(Math.abs)); };
    a.loop = true; a.play(); let most = 0; for (let i = 0; i < 20; i++) { advanceTime(16); most = Math.max(most, loud()); }
    assert(most < 1e-4, 'connected to nothing, it is silent: ' + most);
    src.connect(gain).connect(an).connect(ac.destination);
    until(() => { advanceTime(16); return loud() > 0.01; }, () => 'connected, it is heard: ' + loud());
    gain.gain.value = 0; until(() => { advanceTime(16); return loud() < 1e-4; }, () => 'a gain of nothing: ' + loud());
    a.pause();
}
console.log('audio element ok');
