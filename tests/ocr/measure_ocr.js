// How well and how fast bro.ocr reads, by kind of page, in one table:
//   bro-headless <appdir> tests/ocr/measure_ocr.js
// It judges nothing: tests/ocr/test_ocr_read.js does.
//
// error: edits from what was read to what is written, to a hundred letters of it.
// unsure: words with a confidence under 0.5. The rest is the reader's own `picture`.

const LINES = [
    'The committee met on Tuesday to discuss the plan.',
    'Three members were absent, and two had sent letters;',
    'both asked for the vote to be moved to 14 March.',
    'A budget of 2,750 was approved without changes.',
    'Questions about the garden wall remain open.',
];
const PAGE = Array.from({ length: 40 }, (_, i) => `${LINES[i % 5]} ${LINES[(i * 2 + 1) % 5]}`);
const FONTS = ['serif', 'sans-serif', 'monospace'];

function draw(font, px, { dark = false, lines = LINES } = {}) {
    const c = new OffscreenCanvas(8, 8), g = c.getContext('2d');
    g.font = `${px}px ${font}`;
    c.width = Math.ceil(Math.max(...lines.map((l) => g.measureText(l).width)) + 4 * px);
    c.height = Math.ceil((lines.length * 1.6 + 2) * px);
    g.fillStyle = dark ? '#202428' : '#fff';
    g.fillRect(0, 0, c.width, c.height);
    g.fillStyle = dark ? '#d8dce0' : '#111';
    g.font = `${px}px ${font}`;
    lines.forEach((l, i) => g.fillText(l, 2 * px, (i + 1) * 1.6 * px + px * 0.4));
    return c;
}

/// Turned by degrees, blurred, and with noise that is the same every time.
function worse(from, { turn = 0, blur = 0, noise = 0 }) {
    const c = new OffscreenCanvas(from.width, from.height), g = c.getContext('2d');
    g.fillStyle = '#fff';
    g.fillRect(0, 0, c.width, c.height);
    if (blur) g.filter = `blur(${blur}px)`;
    g.translate(c.width / 2, c.height / 2);
    g.rotate(turn * Math.PI / 180);
    g.drawImage(from, -c.width / 2, -c.height / 2);
    const image = g.getImageData(0, 0, c.width, c.height);
    let seed = 7;
    for (let i = 0; noise && i < image.data.length; i += 4) {
        seed = (seed * 1103515245 + 12345) % 2147483648;
        const d = (seed / 2147483648 - 0.5) * 2 * noise;
        for (let k = 0; k < 3; k++) image.data[i + k] = Math.max(0, Math.min(255, image.data[i + k] + d));
    }
    return image;
}

async function jpeg(from, quality) {
    return createImageBitmap(await from.convertToBlob({ type: 'image/jpeg', quality }));
}

function errors(got, want) {
    const a = got.replace(/\s+/g, ' ').trim(), b = want.replace(/\s+/g, ' ').trim();
    let row = Array.from({ length: b.length + 1 }, (_, i) => i);
    for (let i = 1; i <= a.length; i++) {
        const next = [i];
        for (let k = 1; k <= b.length; k++) next.push(Math.min(row[k] + 1, next[k - 1] + 1, row[k - 1] + (a[i - 1] === b[k - 1] ? 0 : 1)));
        row = next;
    }
    return row[b.length] / b.length;
}

// 11 points are 46 pixels at 300 to the inch, 30 at 200, 23 at 150 and 15 at 100.
const KINDS = [
    ['300 dpi, sharp', (f) => draw(f, 46)],
    ['200 dpi, sharp', (f) => draw(f, 30)],
    ['150 dpi, sharp', (f) => draw(f, 23)],
    ['100 dpi, sharp', (f) => draw(f, 15)],
    ['300 dpi, blur 2', (f) => worse(draw(f, 46), { blur: 2 })],
    ['200 dpi, blur 0.7', (f) => worse(draw(f, 30), { blur: 0.7 })],
    ['200 dpi, blur 1.2', (f) => worse(draw(f, 30), { blur: 1.2 })],
    ['200 dpi, blur 2', (f) => worse(draw(f, 30), { blur: 2 })],
    ['200 dpi, noise 40', (f) => worse(draw(f, 30), { noise: 40 })],
    ['200 dpi, blur 1.2, noise 40', (f) => worse(draw(f, 30), { blur: 1.2, noise: 40 })],
    ['200 dpi, turned 1', (f) => worse(draw(f, 30), { turn: 1 })],
    ['150 dpi, blur 0.7, noise 30, turned 1', (f) => worse(draw(f, 23), { turn: 1, blur: 0.7, noise: 30 })],
    ['200 dpi, JPEG 0.4', (f) => jpeg(draw(f, 30), 0.4)],
    ['screen, 14 px, light', (f) => draw(f, 14)],
    ['screen, 14 px, dark', (f) => draw(f, 14, { dark: true })],
    ['200 dpi, blur 6 (to be refused)', (f) => worse(draw(f, 30), { blur: 6 })],
    ['full page, 200 dpi', (f) => draw(f, 30, { lines: PAGE }), PAGE],
    ['full page, 150 dpi, blur 0.7, noise 30', (f) => worse(draw(f, 23, { lines: PAGE }), { blur: 0.7, noise: 30 }), PAGE],
];

const row = (...cells) => cells.map((c, i) => (i < 2 ? String(c).padEnd(i ? 11 : 39) : String(c).padStart(8))).join('');
console.log(row('page', 'font', 'error %', 'seconds', 'unsure', 'misfit', 'height', 'blur', 'noise', 'dpi') + '  read');
const samples = [];
for (const [name, make, lines = LINES] of KINDS)
    for (const font of FONTS) {
        const image = await make(font), from = perf.now();
        const r = bro.ocr.read(image);
        const seconds = (perf.now() - from) / 1000, p = r.picture, error = errors(r.text, lines.join(' '));
        const how = r.refused ? `refused: ${r.refused}` : r.complete ? 'whole' : 'out of time';
        console.log(row(name, font, r.refused ? '-' : (error * 100).toFixed(1), seconds.toFixed(2), r.words.filter((w) => w.confidence < 0.5).length, p.misfit, p.letterHeight, p.blur, p.noise, p.dpi) + `  ${how}`);
        if (!r.refused && error > 0.02) samples.push(`${name}, ${font}: ${JSON.stringify(r.text.slice(0, 300))}`);
    }
if (samples.length) console.log(`\nWhat was read where more than 2 % is wrong:\n${samples.join('\n')}`);
