// bro.score: the text form, exact time, and the changes made to a score.
const S = bro.score;
const fails = (text) => { try { S.parse(text, { format: 'text' }); } catch (e) { return e; } return null; };
const names = (s, part) => [...s.events(part)].flatMap((x) => x.event.notes.map((n) => S.pitchName(n))).join(' ');

const text = `
@title Test Piece
@composer Nobody
@time 3/4
@key G
@tempo 132 Allegretto
@part Violin
|: !mp (D5:4 B4 G4) | "Am7" A4:2 C5:4~ | !< C5:4* 3{D5:8 E5 F#5} [G4 B4]:4> !f :|
{time 2/4} g{A4:16} G4:4.@trill A4:8 | {key D} D5:2@fermata |]
lyrics: One two three four five
@part Piano
1.1: B4:2. | C5 | A4 | R | R |]
1.2: G4:4 r G4 | E4:2. | D4 | R | R |]
2.1: {pedal down} G2:4 D3 D3 {pedal up} | A2 E3 E3 | D2:4 A2 C3 | G2:2 | D2 |]
`;
const s = S.parse(text);
assert(s.title === 'Test Piece' && s.bars.length === 5 && s.parts.length === 2, 'read: ' + s.bars.length + ' bars');
assert(s.check().length === 0, 'adds up: ' + JSON.stringify(s.check()));
assert(s.bars[2].repeatEnd === 2 && s.bars[0].repeatStart, 'repeat');
assert(s.bars[3].length.eq(S.fraction('1/2')) && s.bars[4].key.fifths === 2, 'time and key change');
assert(s.length.eq(S.fraction('13/4')), 'length ' + s.length);
assert(s.parts[1].staves === 2 && s.parts[1].bars[0].voices.length >= 5, 'piano staves and voices');
const triplet = s.parts[0].bars[2].voices[0][1];
assert(triplet.length.eq(S.fraction(1, 12)) && triplet.tuplet.n === 3 && triplet.tuplet.start, 'triplet ' + triplet.length);
assert(s.parts[0].bars[0].voices[0][0].lyrics[0].text === 'One', 'lyrics');

// Written and read again it is the same, and so is JSON.
const again = S.parse(s.toText());
assert(JSON.stringify(again) === JSON.stringify(s), 'the text comes back the same:\n' + s.toText() + '\n' + again.toText());
assert(JSON.stringify(s.clone()) === JSON.stringify(s), 'clone');

// Mistakes say where.
const long = fails('@time 3/4\nC4:4 D4 E4 F4 | G4:2. |]');
assert(long && long.line === 2 && long.bar === 1 && /too long/.test(long.message), 'too long: ' + (long && long.message));
const odd = fails('C4:4 D4 H4 F4 |]');
assert(odd && /not understood/.test(odd.message), 'unknown: ' + (odd && odd.message));

// Transposition keeps the spelling.
const up = S.parse('@key D\nD4:4 F#4 A4 C#5 | E4 G4 Bb4 D5 |]');
assert(names(up.transpose('m3')) === 'F4 A4 C5 E5 G4 Bb4 Db5 F5', 'up a minor third: ' + names(up.transpose('m3')));
assert(up.transpose('m3').bars[0].key.fifths === -1, 'to F');
assert(names(up.transpose({ to: 'Eb' })) === 'Eb4 G4 Bb4 D5 F4 Ab4 Cb5 Eb5', 'to E flat: ' + names(up.transpose({ to: 'Eb' })));
assert(names(up.transpose('M3').transpose('-M3')) === names(up), 'there and back');

const line = S.parse('C4:4 D4 E4 G4 |]');
assert(names(line.invert('C4')) === 'C4 B3 A3 F3', 'inverted: ' + names(line.invert('C4')));
assert(names(line.invert('C4', { exact: true })) === 'C4 Bb3 Ab3 F3' || names(line.invert('C4', { exact: true })) === 'C4 A#3 G#3 F3', 'exactly: ' + names(line.invert('C4', { exact: true })));
assert(names(line.retrograde()) === 'G4 E4 D4 C4', 'backwards: ' + names(line.retrograde()));
const wide = line.augment(2);
assert(wide.bars.length === 2 && wide.check().length === 0 && wide.parts[0].bars[0].voices[0][0].base === 2, 'augmented');
console.log('score model ok');
