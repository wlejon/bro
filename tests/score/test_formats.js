// bro.score: MusicXML, MIDI and ABC, there and back.
const S = bro.score;
const fs = require('fs');
const os = require('os');
const path = require('path');
const sounds = (s) => [...s.events()].filter((x) => x.event.notes.length && !x.event.grace).map((x) => `${x.part}@${x.time}:${x.event.notes.map((n) => S.midiOf(n)).sort().join('+')}/${x.event.length}`).sort().join(' ');

const s = S.parse(`
@title Formats
@composer Nobody
@time 4/4
@key Eb
@tempo 96 Andante
@part Clarinet
|: !p (Eb4:8 F4 G4 Ab4) Bb4:2~ | Bb4:4* 3{C5:8 D5 Eb5} !f F5:4.> G4:8 :|
{words dolce} g{F4:16} Eb4:1@fermata |]
lyrics: La la la la loo
@part Piano
1: "Eb" [G4 Bb4]:2 "Bb7" [Ab4 D5] | "Eb/G" [G4 Bb4 Eb5]:1 | R |]
2: Eb2:4 Bb2 {clef treble} G3 Bb3 | {clef bass} Eb2:1 | Eb2 |]
`);

const xml = s.encode('musicxml');
assert(/<score-partwise/.test(xml) && /<transpose>/.test(xml), 'MusicXML has the clarinet transposing');
const fromXml = S.parse(xml);
assert(sounds(fromXml) === sounds(s), 'MusicXML notes:\n' + sounds(s) + '\n' + sounds(fromXml));
assert(fromXml.title === 'Formats' && fromXml.bars[0].key.fifths === -3 && fromXml.bars[1].repeatEnd === 2, 'MusicXML bars');
assert(fromXml.parts[1].bars[0].chords.map((c) => c.text).join() === 'Eb,Bb7', 'MusicXML chords');
assert(fromXml.parts[0].bars[0].voices[0][0].lyrics[0].text === 'La', 'MusicXML lyrics');
assert(fromXml.parts[0].bars[0].voices[0][0].slurStart, 'MusicXML slurs');

const mxl = s.encode('mxl');
assert(mxl[0] === 0x50 && mxl[1] === 0x4b && sounds(S.parse(mxl)) === sounds(s), 'mxl');

const midi = s.encode('midi');
const fromMidi = S.parse(midi);
const keys = (x) => x.perform({ human: 0, repeats: true }).notes.filter((n) => !n.grace).map((n) => n.midi).sort().join();
assert(String.fromCharCode(...midi.subarray(0, 4)) === 'MThd', 'MIDI header');
assert(fromMidi.check().length === 0, 'MIDI bars add up: ' + JSON.stringify(fromMidi.check()));
const [k0, k1] = [keys(s).split(',').length, keys(fromMidi).split(',').length];
assert(k1 >= k0 && k1 <= k0 + 2, 'MIDI has the notes: ' + k0 + ', ' + k1);

const tune = S.parse('X:1\nT:Reel\nM:4/4\nL:1/8\nQ:1/4=120\nK:D\n|:"D"d2fd Adfd|(3efg fe dBAF:|^c4 z4|]\n');
assert(tune.title === 'Reel' && tune.bars[0].key.fifths === 2 && tune.bars[1].repeatEnd === 2, 'ABC header and repeat');
assert(S.pitchName(tune.parts[0].bars[0].voices[0][1].notes[0]) === 'F#5', 'the key is on ABC notes');
assert(sounds(S.parse(tune.encode('abc'))) === sounds(tune), 'ABC comes back:\n' + tune.encode('abc'));

const file = path.join(fs.mkdtempSync(path.join(os.tmpdir(), 'bro_score_test_')), 'a.musicxml');
s.write(file);
assert(sounds(S.read(file)) === sounds(s), 'through a file');
console.log('score formats ok');
