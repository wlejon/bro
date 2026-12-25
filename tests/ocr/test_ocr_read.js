// bro.ocr (docs/ocr-api.js): text drawn by bro, clean and made worse, read back.

const LINES = [
    'The committee met on Tuesday to discuss the plan.',
    'Three members were absent, and two had sent letters;',
    'both asked for the vote to be moved to 14 March.',
    'A budget of 2,750 was approved without changes.',
    'Questions about the garden wall remain open.',
];

function draw(font, px, { dark = false, lines = LINES, width = 0 } = {}) {
    const c = new OffscreenCanvas(8, 8), g = c.getContext('2d');
    g.font = `${px}px ${font}`;
    c.width = Math.ceil(width || Math.max(...lines.map((l) => g.measureText(l).width)) + 4 * px);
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

/// The share of letters that are right, by the edits from one text to the other.
function right(got, want) {
    const a = got.replace(/\s+/g, ' ').trim(), b = want.replace(/\s+/g, ' ').trim();
    let row = Array.from({ length: b.length + 1 }, (_, i) => i);
    for (let i = 1; i <= a.length; i++) {
        const next = [i];
        for (let k = 1; k <= b.length; k++) next.push(Math.min(row[k] + 1, next[k - 1] + 1, row[k - 1] + (a[i - 1] === b[k - 1] ? 0 : 1)));
        row = next;
    }
    return 1 - row[b.length] / b.length;
}

const want = LINES.join(' ');
const FONTS = ['serif', 'sans-serif', 'monospace'];

// 200 to the inch: 11 points are 30 pixels. The bounds are what it reads today (measure_ocr.js has the table), not what is good.
for (const font of FONTS) {
    const r = bro.ocr.read(draw(font, 30));
    assert(right(r.text, want) > 0.94, `${font}, clean: ${JSON.stringify(r.text)}`);
    assert(r.complete && r.scanned && r.lines.length === LINES.length, `${font}: ${r.lines.length} lines`);
    const word = r.words.find((w) => w.text === 'committee');
    assert(word && word.x > 60 && word.x < 200 && word.y < 60 && word.y + word.height > 48, `${font}: ${JSON.stringify(word)}`);
    assert(r.words.every((w) => w.confidence >= 0 && w.confidence <= 1), 'confidences are from 0 to 1');
}

for (const font of FONTS) {
    const cases = {
        'turned by a degree': worse(draw(font, 30), { turn: 1 }),
        '150 to the inch, all of it': worse(draw(font, 23), { turn: 1, blur: 0.7, noise: 30 }),
    };
    for (const [name, image] of Object.entries(cases)) {
        const r = bro.ocr.read(image), share = right(r.text, want);
        assert(share > (name.startsWith('150') ? 0.6 : 0.94), `${font}, ${name}: ${(share * 100).toFixed(1)} %: ${JSON.stringify(r.text)}`);
        if (name.startsWith('turned')) assert(Math.abs(r.skew - 1) < 0.3, `turned by ${r.skew}`);
    }
}

// As JPEG.
{
    const blob = await draw('serif', 30).convertToBlob({ type: 'image/jpeg', quality: 0.4 });
    const share = right(bro.ocr.read(await createImageBitmap(blob)).text, want);
    assert(share > 0.93, `JPEG: ${(share * 100).toFixed(1)} %`);
}

// Small text of a user interface, dark on light and light on dark.
for (const dark of [false, true]) {
    const r = bro.ocr.read(draw('sans-serif', 14, { dark })), share = right(r.text, want);
    assert(share > 0.78, `14 pixels, ${dark ? 'dark' : 'light'}: ${(share * 100).toFixed(1)} %: ${JSON.stringify(r.text)}`);
}

// A page nobody could read is refused, not guessed at.
{
    const r = bro.ocr.read(worse(draw('serif', 30), { blur: 6 }));
    assert(r.text === '' && r.words.length === 0, `too blurred: ${JSON.stringify(r.text)}`);
    const clean = bro.ocr.read(draw('serif', 30));
    assert(clean.refused === null && clean.picture.letterHeight > 8 && clean.picture.letterHeight < 20, JSON.stringify(clean.picture));
}

// A ruled table.
{
    const c = new OffscreenCanvas(900, 260), g = c.getContext('2d');
    g.fillStyle = '#fff';
    g.fillRect(0, 0, 900, 260);
    g.fillStyle = '#000';
    g.font = '28px sans-serif';
    const rows = [['Name', 'City', 'Total'], ['Miller', 'London', '1,250'], ['Garcia', 'Madrid', '980']];
    rows.forEach((row, y) => row.forEach((s, x) => g.fillText(s, 60 + x * 260, 73 + y * 60)));
    for (let y = 0; y <= 3; y++) g.fillRect(40, 30 + y * 60, 780, 2);
    for (let x = 0; x <= 3; x++) g.fillRect(40 + x * 260, 30, 2, 182);
    const r = bro.ocr.read(c);
    assert(r.tables.length === 1 && r.tables[0].rows.length === 3 && r.tables[0].rows.every((row) => row.length === 3) && right(r.tables[0].rows.flat().join(' '), rows.flat().join(' ')) > 0.94, JSON.stringify([r.tables, r.text]));
}

// Commas under letters without tails, large and small: they stand in the line they belong to.
for (const font of FONTS) for (const px of [46, 31, 16]) {
    const lines = ['Three members were absent, and two had sent letters;', 'Ann, Ben, Cem; Dora. Eli, Fay'], text = bro.ocr.read(draw(font, px, { lines })).text;
    // A semicolon of 16 pixels may lose its dot.
    assert((text.match(px > 20 ? /,/g : /[,;]/g) || []).length === (px > 20 ? 4 : 6) &&text.split('\n').length === 2, `${font} ${px}: ${JSON.stringify(text)}`);
}

// Nothing there, and what is no picture.
{
    const blank = new ImageData(200, 100);
    blank.data.fill(255);
    const r = bro.ocr.read(blank);
    assert(r.text === '' && r.words.length === 0, 'an empty page says nothing');
    let threw = 0;
    for (const bad of [() => bro.ocr.read({}), () => bro.ocr.read(blank, { lang: '../x' })]) try { bad(); } catch { threw++; }
    assert(threw === 2, 'bad arguments throw');
}
