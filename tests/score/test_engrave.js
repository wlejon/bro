// bro.score: the engraved page, as numbers and as SVG, and the cursor on it.
const S = bro.score;
const s = S.parse(`
@title Engraved
@composer Nobody
@time 4/4
@key A
@tempo 90 Moderato
@part Violin
!p (A4:8 B4 C#5 D5) E5:4. F5:8 | [Bb4 C#5 Eb5]:4 3{A4:8 B4 C#5} g{G5:16} F#5:2@trill | "A" C6:16 B5 A5 G#5 A5:8. B5:16 !< C#4:4> r !f |
A3:1~ | A3:2 C5:4 D5 | {key C} |: E5:1@fermata :| R | {time 6/8} C5:8 D5 E5 F5 G5 A5 | C5:2. |]
lyrics: Sing a song of six- pence now
@part Piano
1.1: E5:1 | D5 | C#5 | C5 | B4 | R | R | A4:2. | G4 |]
1.2: C#5:2 B4 | A4:1 | A4 | A4 | G4 | R | R | F4:2. | E4 |]
2.1: {pedal down} A2:4 E3 A3 {pedal up} C#4 | {clef treble} D4:1 | {clef bass} A2 | A2 | E2 | C2 | R | F2:2. | C2 |]
`);
const e = s.engrave({ width: 700, space: 6 });
assert(e.pages.length === 1 && e.bars.length === s.bars.length && e.lines >= 2, 'lines: ' + e.lines);

// Every line but the last fills the page, and its bars follow each other.
for (let l = 0; l < e.lines; l++) {
    const bars = e.bars.filter((b) => b.system === l);
    for (let i = 1; i < bars.length; i++) assert(Math.abs(bars[i].x - bars[i - 1].x - bars[i - 1].width) < 0.01, 'bars adjoin');
    const end = bars[bars.length - 1].x + bars[bars.length - 1].width;
    assert(end <= 660.5, 'inside the margin: ' + end);
    if (l < e.lines - 1) assert(end > 659, 'line ' + l + ' is full: ' + end);
}
// Lines of music do not run into each other.
const tops = [...new Set(e.bars.map((b) => b.y))];
for (let i = 1; i < tops.length; i++) assert(tops[i] - tops[i - 1] > e.bars[0].height, 'lines apart');

const svg = e.svg(0);
assert(svg.startsWith('<svg ') && svg.endsWith('</svg>') && !/NaN|undefined|Infinity/.test(svg), 'the numbers are numbers');
assert(/>Engraved</.test(svg) && />Moderato </.test(svg) && />Sing</.test(svg), 'words');
const drawn = new Set([...svg.matchAll(/data-note="(\d+)"/g)].map((m) => Number(m[1])));
e.notes.forEach((n, i) => assert(drawn.has(i) || n.event.hidden, 'drawn: note ' + i + ' of bar ' + n.bar));

// Accidentals of a chord do not touch.
const chord = e.notes.findIndex((n) => n.part === 0 && n.event.notes.length === 3);
const signs = e.pages[0].items.filter((i) => i.ref === chord && /^accidental/.test(i.name));
assert(signs.length === 3 || signs.length === 2, 'accidentals: ' + signs.length);
for (const a of signs) for (const b of signs) if (a !== b) assert(Math.abs(a.x - b.x) > 0.6 * a.size || Math.abs(a.y - b.y) > 2 * a.size, 'accidentals apart');

// Places, and the cursor through a performance.
const spot = e.locate(0, 2);
assert(spot.x > e.bars[0].x && spot.x < e.bars[0].x + e.bars[0].width, 'a place in its bar');
const back = e.hit(0, spot.x + 1, spot.y + 5);
assert(back.bar === 0 && back.quarter === 2, 'and under the pointer: ' + JSON.stringify(back));
// The head under the pointer, and the pitch its place stands for.
const first = e.notes.findIndex((n) => n.part === 0 && n.bar === 0 && n.index === 1);
const head = e.pages[0].items.find((i) => i.ref === first && i.head === 0);
const under = e.noteAt(0, head.x + 0.5 * head.size, head.y);
assert(under && under.id === first && under.note === 0, 'a head: ' + JSON.stringify(under));
const there = e.hit(0, head.x + 0.5 * head.size, head.y);
assert(there.part === 0 && there.staff === 0 && S.pitchName(there.pitch) === 'B4', 'its pitch: ' + JSON.stringify(there));
assert(e.notesIn(0, head.x - 1, head.y - 1, head.x + head.size, head.y + 1).includes(first), 'a box takes it');
assert(e.staves.length === e.lines * 3, 'three staves to a line');
const p = s.perform({ human: 0 });
let last = null;
for (let t = 0; t < p.duration; t += 0.1) {
    const c = e.at(p, t);
    assert(c && isFinite(c.x), 'a cursor at ' + t);
    if (last && last.order === c.order) assert(c.x >= last.x - 1e-6, 'it goes forward');
    last = c;
}
assert(e.sounding(p, p.notes[0].time + 0.05).length >= 3, 'three voices sound at the start');

// A tempo's note begins after its words: in Georgia's bold these are 9.67 times their size long.
{
    const [, x, size, note] = /<text x="([\d.]+)"[^>]*font-size="([\d.]+)"[^>]*>Andante con moto <\/text>\s*<path d="([^"]*)"/.exec(bro.score.parse('@time 6/8\n@tempo 3/8=58 Andante con moto\n@part Piano\nD5:2.').engrave().svg(0));
    const left = Math.min(...note.match(/[\d.]+ [\d.]+/g).map((q) => Number(q.split(' ')[0]))), ends = Number(x) + 9.67 * size;
    assert(left > ends && left < ends + 1.5 * size, `the words end at ${ends}, the note begins at ${left}`);
}

// Pages of a height.
const pages = s.engrave({ width: 500, height: 420, space: 6 });
assert(pages.pages.length > 1 && pages.pages.every((q) => q.height === 420), 'pages: ' + pages.pages.length);

// A canvas has the ink too.
const canvas = document.createElement('canvas');
canvas.width = e.pages[0].width;
canvas.height = e.pages[0].height;
const ctx = canvas.getContext('2d');
e.draw(ctx, 0);
const data = ctx.getImageData(0, 0, canvas.width, canvas.height).data;
let ink = 0;
for (let i = 3; i < data.length; i += 4) if (data[i] > 128) ink++;
assert(ink > 3000 && ink < canvas.width * canvas.height / 4, 'ink: ' + ink);

// In a page, with the cursor shown.
const box = document.createElement('div');
document.body.appendChild(box);
const view = s.view(box, { width: 700 });
view.show(p, 1);
assert(box.querySelectorAll('svg').length === 1 && view.cursor.style.display === 'block', 'a view');
view.show(null);
assert(view.cursor.style.display === 'none', 'the cursor is put away');
view.remove();
console.log('score engraving ok');
