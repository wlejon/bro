// speechSynthesis (host_speech_synthesis.cpp). Headless audio has no device, so nothing is heard.
let changed = false;
speechSynthesis.onvoiceschanged = () => { changed = true; };
assert(waitUntil(() => changed || speechSynthesis.getVoices().length, 20000), 'the voices are listed');
const voices = speechSynthesis.getVoices();
assert(voices.every((v) => v instanceof SpeechSynthesisVoice && v.name && v.voiceURI), 'voices');

const u = new SpeechSynthesisUtterance('Hello there, world.');
assert(u.rate === 1 && u.pitch === 1 && u.volume === 1 && u.voice === null, 'as it starts');
u.rate = 50; u.volume = -1; assert(u.rate === 10 && u.volume === 0, 'kept in range');
u.rate = 2; u.volume = 1;
const got = [];
for (const type of ['start', 'boundary', 'end', 'error', 'pause', 'resume']) u.addEventListener(type, (e) => got.push(e));
const names = () => got.map((e) => e.type).join();
speechSynthesis.speak(u);
assert(speechSynthesis.speaking && !speechSynthesis.pending, 'speaking');
const second = new SpeechSynthesisUtterance('Next.'); let ended = '';
second.onend = () => { ended = 'end'; }; second.onerror = (e) => { ended = e.error; };
speechSynthesis.speak(second);
assert(speechSynthesis.pending, 'one waits');
assert(waitUntil(() => got.some((e) => e.type === 'end' || e.type === 'error'), 20000), 'it ends: ' + names());
if (voices.length) {
    assert(got[0].type === 'start' && got.at(-1).type === 'end', names());
    const words = got.filter((e) => e.type === 'boundary' && e.name === 'word').map((e) => u.text.substr(e.charIndex, e.charLength));
    assert(words[0].startsWith('Hello') && words.some((w) => w.startsWith('world')), 'words: ' + words.join('|'));
    assert(got.at(-1).elapsedTime > 0.2, 'took ' + got.at(-1).elapsedTime);
}
assert(waitUntil(() => ended, 20000), 'then the next');
const third = new SpeechSynthesisUtterance('Never heard.'); let error = '';
third.onerror = (e) => { error = e.error; };
speechSynthesis.pause(); speechSynthesis.speak(third);
assert(speechSynthesis.paused && speechSynthesis.pending && !speechSynthesis.speaking, 'paused');
speechSynthesis.cancel(); speechSynthesis.resume();
assert(error === 'canceled' && !speechSynthesis.pending, 'canceled: ' + error);
console.log('speech synthesis ok');
