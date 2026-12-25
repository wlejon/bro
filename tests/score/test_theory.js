// bro.score: chords, keys, and the checker of voices.
const S = bro.score;
const notes = (c) => S.chordNotes(c).map((n) => n.step + (n.alter > 0 ? '#'.repeat(n.alter) : 'b'.repeat(-n.alter))).join(' ');
const rules = (list) => [...new Set(list.map((f) => f.rule))].join();

assert(notes('F#m7b5') === 'F# A C E' && notes('Bb7') === 'Bb D F Ab' && notes('Cmaj9') === 'C E G B D', 'chord notes: ' + notes('F#m7b5'));
assert(S.roman('G7', 'C') === 'V7' && S.roman('Dm/F', 'C') === 'ii6' && S.roman('Ab', 'C') === 'bVI', 'romans: ' + S.roman('Dm/F', 'C'));
assert(S.chordOfRoman('V7/V', 'C').text === 'D7' && S.chordOfRoman('ii6', 'G').text === 'Am/C', 'from romans: ' + S.chordOfRoman('V7/V', 'C').text);
assert(S.intervalName(S.pitch('C4'), S.pitch('F#4')) === 'A4' && S.pitchName(S.shift('Eb4', 'M3')) === 'G4', 'intervals');

// A chorale phrase: its key, chords and close.
const chorale = S.voiceProgression('I IV V7 I', { key: 'G' });
const a = chorale.analyse();
assert(a.name === 'G major', 'key ' + a.name);
assert(a.chords.map((c) => c.roman.replace(/\d+/g, '')).join(' ') === 'I IV V I', 'chords: ' + a.chords.map((c) => c.roman).join(' '));
assert(a.cadences.some((c) => c.kind === 'perfect' || c.kind === 'imperfect'), 'cadence');
const errors = chorale.checkVoices({ key: 'G' }).filter((f) => f.severity === 'error');
assert(errors.length === 0, 'the voicing breaks no rule: ' + errors.map((f) => f.text).join('; '));

const bad = S.parse('@part Soprano\nG4:2 A4 |]\n@part Bass\nC3:2 D3 |]');
const found = bad.checkVoices({ style: 'loose' });
assert(rules(found) === 'parallel-fifths' && found[0].bar === 0 && found[0].at.eq(S.fraction('1/2')), 'parallel fifths: ' + JSON.stringify(found));
assert(/C3-D3/.test(found[0].text) && found[0].why, 'it says which notes and why: ' + found[0].text);
const crossed = S.parse('@part Alto\nA4:2 D4 |]\n@part Tenor\nE4:2 E4 |]').checkVoices({ style: 'loose' });
assert(rules(crossed) === 'crossing' && crossed[0].at.eq(S.fraction('1/2')), 'crossing: ' + JSON.stringify(crossed));

// First species: good, then with a struck second.
const cantus = '@part Bass\nD3:1 | F3 | E3 | D3 |]';
const good = S.parse('@key D dorian\n@part Alto\nA3:1 | A3 | C#4 | D4 |]\n' + cantus).checkVoices({ style: 'loose', species: 1 });
assert(good.filter((f) => f.severity === 'error').length === 0, 'first species: ' + good.map((f) => f.text).join('; '));
const struck = S.parse('@key D dorian\n@part Alto\nA3:1 | G3 | C#4 | D4 |]\n' + cantus).checkVoices({ style: 'loose', species: 1 });
assert(rules(struck).includes('dissonance'), 'a second is found: ' + rules(struck));

const low = S.parse('@part Violin\nC3:1 |]').checkRange();
assert(low.length === 1 && low[0].severity === 'error', 'a violin has no C3');
console.log('score theory ok');
