// How long a PDF takes (docs/pdf-read-api.js), printed in ms a page: a thousand
// pages of text, and scans in JBIG2, CCITT Group 4 and JPEG 2000. The scans are
// pages drawn at 300 to the inch and coded here, so that what is decoded can be
// held against what was coded.

const enc = (s) => Uint8Array.from(s, (c) => c.charCodeAt(0));

/** A file of objects, each a string or [dictionary, bytes]. */
function pdf(objects) {
    const parts = [enc('%PDF-1.7\n')], at = [];
    let size = parts[0].length;
    const put = (b) => { parts.push(b); size += b.length; };
    objects.forEach((o, i) => {
        at.push(size);
        if (typeof o === 'string') return put(enc(`${i + 1} 0 obj\n${o}\nendobj\n`));
        put(enc(`${i + 1} 0 obj\n<< /Length ${o[1].length} ${o[0]} >>\nstream\n`));
        put(o[1]);
        put(enc('\nendstream\nendobj\n'));
    });
    const start = size;
    put(enc(`xref\n0 ${objects.length + 1}\n0000000000 65535 f \n${at.map((a) => `${String(a).padStart(10, '0')} 00000 n \n`).join('')}`
        + `trailer\n<< /Size ${objects.length + 1} /Root 1 0 R >>\nstartxref\n${start}\n%%EOF\n`));
    const out = new Uint8Array(size);
    let to = 0;
    for (const p of parts) { out.set(p, to); to += p.length; }
    return out;
}

const time = (f) => { const t = perf.now(), value = f(); return [perf.now() - t, value]; };
const say = (what, ms, n) => console.log(`pdf speed: ${what}: ${(ms / n).toFixed(2)} ms a page (${n} pages, ${ms.toFixed(0)} ms)`);

const WORDS = 'the of and to in is that for it as was with be by on not he his but at are this have from or had an they which one you were all her she there would their we him been has when who will no more if out so up said what its about than into them can only other time new some could these two may first then do any like my now over such our man me even most made after also did many off before must well back through years much where your way down should because long each just state people those too mr how little good world make very year still see own work men day get here old between both life being under three never know same last another while us off might great go come since against right came take used himself few house use place during without again home around small however found mrs part school thought went say general once upon war every does got united number hand course water until always public put away'.split(' ');
let seed = 7;
const next = () => (seed = (seed * 1103515245 + 12345) & 0x7fffffff) / 0x7fffffff;
const sentence = (n) => Array.from({ length: n }, () => WORDS[Math.floor(next() * WORDS.length)]).join(' ');
const written = (lines) => `BT /F1 11 Tf 14 TL 56 780 Td (${sentence(3)} ${Math.floor(next() * 1000)}) Tj T* ${Array.from({ length: lines }, () => `(${sentence(13)}) Tj T*`).join('\n')} ET`;
const FONT = '<< /Type /Font /Subtype /Type1 /BaseFont /Times-Roman /Encoding /WinAnsiEncoding >>';

function texts(count) {
    const kids = [], objects = ['<< /Type /Catalog /Pages 2 0 R >>', '', FONT];
    for (let i = 0; i < count; i++) {
        kids.push(`${objects.length + 1} 0 R`);
        objects.push(`<< /Type /Page /Parent 2 0 R /Contents ${objects.length + 2} 0 R /Resources << /Font << /F1 3 0 R >> >> >>`, ['', enc(written(50))]);
    }
    objects[1] = `<< /Type /Pages /Kids [${kids.join(' ')}] /Count ${count} /MediaBox [0 0 595 842] >>`;
    return pdf(objects);
}

function scans(count, w, h, dict, data) {
    const kids = [], objects = ['<< /Type /Catalog /Pages 2 0 R >>', ''];
    for (let i = 0; i < count; i++) {   // each its own picture, as in a scanned book
        kids.push(`${objects.length + 1} 0 R`);
        objects.push(`<< /Type /Page /Parent 2 0 R /Contents ${objects.length + 2} 0 R /Resources << /XObject << /P ${objects.length + 3} 0 R >> >> >>`,
            ['', enc('595 0 0 842 0 0 cm /P Do')], [`/Type /XObject /Subtype /Image /Width ${w} /Height ${h} /ColorSpace /DeviceGray ${dict}`, data]);
    }
    objects[1] = `<< /Type /Pages /Kids [${kids.join(' ')}] /Count ${count} /MediaBox [0 0 595 842] >>`;
    return pdf(objects);
}

// ── A thousand pages of text ──
{
    const file = texts(1000), [opening, doc] = time(() => bro.pdf.open(file));
    say('open, text', opening, 1000);
    say('sizes', time(() => doc.pageSizes)[0], 1000);
    const n = 100;
    say('text', time(() => { for (let i = 1; i <= n; i++) assert(doc.page(i).text().length > 2000, `page ${i} says little`); })[0], n);
    say('render at 150 dpi', time(() => { for (let i = 1; i <= 20; i++) doc.page(500 + i).render(undefined, { scale: 150 / 72 }); })[0], 20);
    let pages = 0;
    const [searching] = time(() => { for (let i = 1; i <= 1000; i++) pages += doc.search('water', { pages: [i] }).length ? 1 : 0; });
    say('search', searching, 1000);
    assert(pages > 500, `found on ${pages} pages`);
    say('search again', time(() => { for (let i = 1; i <= 1000; i++) doc.search('house', { pages: [i] }); })[0], 1000);
    assert(doc.problems.length === 0, doc.problems.join('; '));
    doc.close();
}

// ── The arithmetic coder of JBIG2 and JPEG 2000 ──

const QE = '5601 3401 1801 0AC1 0521 0221 5601 5401 4801 3801 3001 2401 1C01 1601 5601 5401 5101 4801 3801 3401 3001 2801 2401 2201 1C01 1801 1601 1401 1201 1101 0AC1 09C1 08A1 0521 0441 02A1 0221 0141 0111 0085 0049 0025 0015 0009 0005 0001 5601'
    .split(' ').map((v) => parseInt(v, 16));
const MPS = [1, 2, 3, 4, 5, 38, 7, 8, 9, 10, 11, 12, 13, 29, 15, 16, 17, 18, 19, 20, 21, 22, 23, 24, 25, 26, 27, 28, 29, 30, 31, 32, 33, 34, 35, 36, 37, 38, 39, 40, 41, 42, 43, 44, 45, 45, 46];
const LPS = [1, 6, 9, 12, 29, 33, 6, 14, 14, 14, 17, 18, 20, 21, 14, 14, 15, 16, 17, 18, 19, 19, 20, 21, 22, 23, 24, 25, 26, 27, 28, 29, 30, 31, 32, 33, 34, 35, 36, 37, 38, 39, 40, 41, 42, 43, 46];
const TURN = [0, 6, 14];

class Coder {
    constructor(contexts) {
        this.cx = new Uint8Array(contexts);   // the state << 1 | the likelier bit
        this.out = [0];
        this.a = 0x8000;
        this.c = 0;
        this.ct = 12;
    }
    byte() {
        const { out } = this;
        if (out[out.length - 1] !== 0xFF && this.c >= 0x8000000) {
            out[out.length - 1]++;
            this.c &= 0x7FFFFFF;
        }
        if (out[out.length - 1] === 0xFF) {
            out.push(this.c >>> 20);
            this.c &= 0xFFFFF;
            this.ct = 7;
        } else {
            out.push(this.c >>> 19);
            this.c &= 0x7FFFF;
            this.ct = 8;
        }
    }
    put(k, bit) {
        const s = this.cx[k], i = s >> 1, qe = QE[i];
        this.a -= qe;
        if (bit === (s & 1)) {
            if (this.a & 0x8000) {
                this.c += qe;
                return;
            }
            if (this.a < qe) this.a = qe;
            else this.c += qe;
            this.cx[k] = MPS[i] << 1 | bit;
        } else {
            if (this.a < qe) this.c += qe;
            else this.a = qe;
            this.cx[k] = LPS[i] << 1 | (TURN.includes(i) ? bit : s & 1);
        }
        do {
            this.a <<= 1;
            this.c <<= 1;
            if (--this.ct === 0) this.byte();
        } while (!(this.a & 0x8000));
    }
    end() {
        const top = this.c + this.a;
        this.c |= 0xFFFF;
        if (this.c >= top) this.c -= 0x8000;
        this.c <<= this.ct;
        this.byte();
        this.c <<= this.ct;
        this.byte();
        if (this.out[this.out.length - 1] === 0xFF) this.out.pop();
        return this.out.slice(1);
    }
}

const be = (v, n) => Array.from({ length: n }, (_, i) => v >>> 8 * (n - 1 - i) & 255);

/** `ink`: a byte to a pixel, 1 for black. */
function jbig2(ink, w, h) {
    const coder = new Coder(1 << 16), W = w + 8, px = new Uint8Array(W * (h + 2));   // with a border
    for (let y = 0; y < h; y++) px.set(ink.subarray(y * w, y * w + w), (y + 2) * W + 4);
    for (let y = 0; y < h; y++) {
        let i = (y + 2) * W + 4;
        for (let x = 0; x < w; x++, i++) {
            const a = i - W, b = a - W;
            const k = px[i - 1] | px[i - 2] << 1 | px[i - 3] << 2 | px[i - 4] << 3 | px[a + 3] << 4 | px[a + 2] << 5 | px[a + 1] << 6 | px[a] << 7 | px[a - 1] << 8 | px[a - 2] << 9 | px[a - 3] << 10
                | px[b + 2] << 11 | px[b + 1] << 12 | px[b] << 13 | px[b - 1] << 14 | px[b - 2] << 15;
            coder.put(k, px[i]);
        }
    }
    const data = [...be(w, 4), ...be(h, 4), ...be(0, 8), 0, 0, 3, 0xFF, 0xFD, 0xFF, 2, 0xFE, 0xFE, 0xFE], body = coder.end();
    return Uint8Array.from([...be(0, 4), 48, 0, 1, ...be(19, 4), ...be(w, 4), ...be(h, 4), ...be(0, 8), 0, 0, 0,
        ...be(1, 4), 38, 0, 1, ...be(data.length + body.length + 2, 4), ...data, ...body, 0xFF, 0xAC]);
}

// ── Group 4 ──

const WHITE = '00110101 000111 0111 1000 1011 1100 1110 1111 10011 10100 00111 01000 001000 000011 110100 110101 101010 101011 0100111 0001100 0001000 0010111 0000011 0000100 0101000 0101011 0010011 0100100 0011000 00000010 00000011 00011010 00011011 00010010 00010011 00010100 00010101 00010110 00010111 00101000 00101001 00101010 00101011 00101100 00101101 00000100 00000101 00001010 00001011 01010010 01010011 01010100 01010101 00100100 00100101 01011000 01011001 01011010 01011011 01001010 01001011 00110010 00110011 00110100 11011 10010 010111 0110111 00110110 00110111 01100100 01100101 01101000 01100111 011001100 011001101 011010010 011010011 011010100 011010101 011010110 011010111 011011000 011011001 011011010 011011011 010011000 010011001 010011010 011000 010011011'.split(' ');
const BLACK = '0000110111 010 11 10 011 0011 0010 00011 000101 000100 0000100 0000101 0000111 00000100 00000111 000011000 0000010111 0000011000 0000001000 00001100111 00001101000 00001101100 00000110111 00000101000 00000010111 00000011000 000011001010 000011001011 000011001100 000011001101 000001101000 000001101001 000001101010 000001101011 000011010010 000011010011 000011010100 000011010101 000011010110 000011010111 000001101100 000001101101 000011011010 000011011011 000001010100 000001010101 000001010110 000001010111 000001100100 000001100101 000001010010 000001010011 000000100100 000000110111 000000111000 000000100111 000000101000 000001011000 000001011001 000000101011 000000101100 000001011010 000001100110 000001100111 0000001111 000011001000 000011001001 000001011011 000000110011 000000110100 000000110101 0000001101100 0000001101101 0000001001010 0000001001011 0000001001100 0000001001101 0000001110010 0000001110011 0000001110100 0000001110101 0000001110110 0000001110111 0000001010010 0000001010011 0000001010100 0000001010101 0000001011010 0000001011011 0000001100100 0000001100101'.split(' ');
const SHIFTS = { '-3': '0000010', '-2': '000010', '-1': '010', 0: '1', 1: '011', 2: '000011', 3: '0000011' };   // a1 - b1

class BitWriter {
    constructor(stuffed) { Object.assign(this, { out: [], byte: 0, left: 8, stuffed }); }
    bit(b) {
        this.byte |= b << --this.left;
        if (this.left) return;
        this.out.push(this.byte);
        this.left = this.stuffed && this.byte === 0xFF ? 7 : 8;
        this.byte = 0;
    }
    code(s) { for (let i = 0; i < s.length; i++) this.bit(s.charCodeAt(i) & 1); }
    number(v, n) { while (n--) this.bit(v >> n & 1); }
    end() {
        const after = this.stuffed && this.left === 7 && this.out[this.out.length - 1] === 0xFF;
        if (this.left < (after ? 7 : 8) || after) this.out.push(this.byte);
        return this.out;
    }
}

function group4(ink, w, h) {
    const bits = new BitWriter(false);
    const run = (n, black) => {
        const t = black ? BLACK : WHITE;
        for (; n >= 1728 + 64; n -= 1728) bits.code(t[63 + 27]);
        if (n >= 64) bits.code(t[63 + (n >> 6)]);
        bits.code(t[n & 63]);
    };
    let above = [w, w, w];
    for (let y = 0; y < h; y++) {
        const row = [], from = y * w;
        for (let x = 0, last = 0; x < w; x++) if (ink[from + x] !== last) { last = ink[from + x]; row.push(x); }
        row.push(w, w, w);
        let a0 = -1, black = 0, i = 0, b = 0;   // row[i]: a1
        while (a0 < w) {
            while (b > 0 && above[b - 1] > a0) b--;
            while (above[b] < w && (above[b] <= a0 || (b & 1) !== black)) b++;
            const a1 = row[i], b1 = above[b], b2 = b1 >= w ? w : above[b + 1];
            if (b2 < a1) {
                bits.code('0001');
                a0 = b2;
            } else if (Math.abs(a1 - b1) <= 3) {
                bits.code(SHIFTS[a1 - b1]);
                a0 = a1;
                black ^= 1;
                i++;
            } else {
                bits.code('001');
                run(a1 - Math.max(a0, 0), black);
                run(row[i + 1] - a1, black ^ 1);
                a0 = row[i + 1];
                i += 2;
            }
        }
        above = row;
    }
    bits.code('000000000001000000000001');
    return Uint8Array.from(bits.end());
}

// ── JPEG 2000: one tile and one layer, the 5/3 wavelet five times over, blocks of 64 ──

function lift(x, n) {   // the low half in front
    if (n < 2) return;
    const at = (i) => x[i < 0 ? -i : i >= n ? 2 * (n - 1) - i : i], low = [], high = [];
    for (let i = 1; i < n; i += 2) x[i] -= (at(i - 1) + at(i + 1)) >> 1;
    for (let i = 0; i < n; i += 2) x[i] += (at(i - 1) + at(i + 1) + 2) >> 2;
    for (let i = 0; i < n; i++) (i & 1 ? high : low).push(x[i]);
    low.concat(high).forEach((v, i) => { x[i] = v; });
}

/** The passes of a block: { data, passes, planes }. */
function block(get, w, h, orient) {
    const W = w + 2, value = new Int32Array(W * (h + 2)), negative = new Uint8Array(value.length), known = new Uint8Array(value.length), state = new Uint8Array(value.length);
    let most = 0;
    for (let y = 0; y < h; y++) for (let x = 0; x < w; x++) {
        const v = get(x, y), i = (y + 1) * W + x + 1;
        value[i] = Math.abs(v);
        negative[i] = v < 0 ? 1 : 0;
        most = Math.max(most, value[i]);
    }
    if (!most) return null;
    const planes = 32 - Math.clz32(most), coder = new Coder(19);
    coder.cx[0] = 4 << 1;
    coder.cx[17] = 3 << 1;
    coder.cx[18] = 46 << 1;
    const zero = (i) => {
        let a = known[i - 1] + known[i + 1], b = known[i - W] + known[i + W];
        const d = known[i - W - 1] + known[i - W + 1] + known[i + W - 1] + known[i + W + 1];
        if (orient === 3) return d >= 3 ? 8 : d === 2 ? (a + b ? 7 : 6) : d === 1 ? 3 + Math.min(a + b, 2) : Math.min(a + b, 2);
        if (orient === 1) [a, b] = [b, a];
        return a === 2 ? 8 : a === 1 ? (b ? 7 : d ? 6 : 5) : b ? 2 + b : Math.min(d, 2);
    };
    const near = (i) => known[i - 1] + known[i + 1] + known[i - W] + known[i + W] + known[i - W - 1] + known[i - W + 1] + known[i + W - 1] + known[i + W + 1];
    const of = (i) => (known[i] ? 1 - 2 * negative[i] : 0), held = (v) => Math.max(-1, Math.min(1, v));
    const found = (i) => {
        let a = held(of(i - 1) + of(i + 1)), b = held(of(i - W) + of(i + W));
        const turn = a < 0 || (!a && b < 0) ? 1 : 0;
        if (turn) { a = -a; b = -b; }
        coder.put(9 + (a ? 3 + b : b), negative[i] ^ turn);
        known[i] = 1;
    };
    const each = (f) => {
        for (let top = 0; top < h; top += 4) for (let x = 0; x < w; x++) for (let y = top; y < Math.min(top + 4, h); y++) f((y + 1) * W + x + 1);
    };
    for (let p = planes - 1; p >= 0; p--) {
        const bit = (i) => value[i] >> p & 1;
        if (p < planes - 1) {
            each((i) => {
                if (known[i] || !near(i)) return;
                coder.put(zero(i), bit(i));
                if (bit(i)) found(i);
                state[i] |= 1;
            });
            each((i) => {
                if (!known[i] || state[i] & 1) return;
                coder.put(state[i] & 2 ? 16 : near(i) ? 15 : 14, bit(i));
                state[i] |= 2;
            });
        }
        for (let top = 0; top < h; top += 4) for (let x = 0; x < w; x++) {
            const at = (y) => (y + 1) * W + x + 1;
            let y = top, sure = false;
            if (top + 4 <= h && [0, 1, 2, 3].every((j) => !known[at(top + j)] && !(state[at(top + j)] & 1) && !near(at(top + j)))) {
                const j = [0, 1, 2, 3].findIndex((k) => bit(at(top + k)));
                coder.put(17, j < 0 ? 0 : 1);
                if (j < 0) continue;
                coder.put(18, j >> 1);
                coder.put(18, j & 1);
                y += j;
                sure = true;
            }
            for (; y < Math.min(top + 4, h); y++, sure = false) {
                const i = at(y);
                if (known[i] || state[i] & 1) continue;
                if (!sure) coder.put(zero(i), bit(i));
                if (bit(i)) found(i);
            }
        }
        for (let i = 0; i < state.length; i++) state[i] &= 2;
    }
    return { data: coder.end(), passes: 3 * planes - 2, planes };
}

class Tree {   // a tag tree
    constructor(w, h, values) {
        this.levels = [{ w, h, nodes: values.map((v) => ({ v, low: 0, known: false })) }];
        while (w > 1 || h > 1) {
            const below = this.levels[this.levels.length - 1];
            w = (w + 1) >> 1;
            h = (h + 1) >> 1;
            const nodes = Array.from({ length: w * h }, () => ({ v: Infinity, low: 0, known: false }));
            below.nodes.forEach((n, i) => {
                const up = nodes[(Math.floor(i / below.w) >> 1) * w + (i % below.w >> 1)];
                up.v = Math.min(up.v, n.v);
            });
            this.levels.push({ w, h, nodes });
        }
    }
    put(bits, x, y, limit) {
        let low = 0;
        for (let k = this.levels.length - 1; k >= 0; k--) {
            const n = this.levels[k].nodes[(y >> k) * this.levels[k].w + (x >> k)];
            n.low = Math.max(n.low, low);
            while (n.low < limit && !n.known) {
                if (n.low === n.v) { bits.bit(1); n.known = true; } else { bits.bit(0); n.low++; }
            }
            low = n.low;
        }
    }
}

function jpeg2000(grey, w, h) {
    const LEVELS = 5, a = Int32Array.from(grey, (v) => v - 128), sizes = [[w, h]];
    for (let l = 0; l < LEVELS; l++) {
        const [cw, ch] = sizes[l];
        const column = new Int32Array(ch);
        for (let x = 0; x < cw; x++) {
            for (let y = 0; y < ch; y++) column[y] = a[y * w + x];
            lift(column, ch);
            for (let y = 0; y < ch; y++) a[y * w + x] = column[y];
        }
        for (let y = 0; y < ch; y++) lift(a.subarray(y * w, y * w + cw), cw);
        sizes.push([(cw + 1) >> 1, (ch + 1) >> 1]);
    }
    const packets = [], GUARD = 2, EXPONENT = [8, 9, 9, 10];
    for (let r = 0; r <= LEVELS; r++) {
        const [fw, fh] = sizes[LEVELS - r], [lw, lh] = r ? sizes[LEVELS - r + 1] : [0, 0];
        const bands = r ? [[1, lw, 0, fw - lw, lh], [2, 0, lh, lw, fh - lh], [3, lw, lh, fw - lw, fh - lh]] : [[0, 0, 0, fw, fh]];
        const bits = new BitWriter(true), body = [];
        bits.bit(1);
        for (const [orient, left, top, bw, bh] of bands) {
            const across = Math.ceil(bw / 64), down = Math.ceil(bh / 64), blocks = [], all = GUARD + EXPONENT[orient] - 1;
            if (!bw || !bh) continue;
            for (let j = 0; j < down; j++) for (let i = 0; i < across; i++)
                blocks.push(block((x, y) => a[(top + j * 64 + y) * w + left + i * 64 + x], Math.min(64, bw - i * 64), Math.min(64, bh - j * 64), orient));
            const seen = new Tree(across, down, blocks.map((b) => (b ? 0 : 1))), empty = new Tree(across, down, blocks.map((b) => (b ? all - b.planes : all)));
            blocks.forEach((b, k) => {
                const x = k % across, y = Math.floor(k / across);
                seen.put(bits, x, y, 1);
                if (!b) return;
                for (let limit = 1; limit <= all - b.planes + 1; limit++) empty.put(bits, x, y, limit);
                const n = b.passes;
                if (n === 1) bits.bit(0);
                else if (n < 6) bits.number(12 + n - 3, 4);
                else if (n < 37) bits.number(0x1E0 + n - 6, 9);
                else bits.number(0xFF80 + n - 37, 16);
                let size = 3 + Math.floor(Math.log2(n));
                for (; b.data.length >> size; size++) bits.bit(1);
                bits.bit(0);
                bits.number(b.data.length, size);
                body.push(b.data);
            });
        }
        packets.push(bits.end(), ...body);
    }
    const length = packets.reduce((n, p) => n + p.length, 0);
    const steps = [EXPONENT[0] << 3, ...Array.from({ length: LEVELS }, () => EXPONENT.slice(1).map((e) => e << 3)).flat()];
    const out = [0xFF, 0x4F, 0xFF, 0x51, ...be(41, 2), 0, 0, ...be(w, 4), ...be(h, 4), ...be(0, 8), ...be(w, 4), ...be(h, 4), ...be(0, 8), 0, 1, 7, 1, 1,
        0xFF, 0x52, 0, 12, 0, 0, 0, 1, 0, LEVELS, 4, 4, 0, 1, 0xFF, 0x5C, ...be(3 + steps.length, 2), GUARD << 5, ...steps,
        0xFF, 0x90, 0, 10, 0, 0, ...be(length + 14, 4), 0, 1, 0xFF, 0x93];
    const all = new Uint8Array(out.length + length + 2);
    all.set(out);
    let to = out.length;
    for (const p of packets) { all.set(p, to); to += p.length; }
    all.set([0xFF, 0xD9], to);
    return all;
}

// ── Scans ──
{
    const page = bro.pdf.open(texts(1)).page(1);
    const greyAt = (dpi) => {
        const { width, height, data } = page.render(undefined, { scale: dpi / 72 }), grey = new Uint8Array(width * height);
        for (let i = 0; i < grey.length; i++) grey[i] = data[4 * i];
        return { width, height, grey };
    };
    const fine = greyAt(300), ink = fine.grey.map((v) => (v < 128 ? 1 : 0)), coarse = greyAt(150);
    const N = 5;
    const kinds = [
        ['JBIG2, 300 dpi', fine, '/BitsPerComponent 1 /Filter /JBIG2Decode', () => jbig2(ink, fine.width, fine.height), ink.map((v) => (v ? 0 : 255))],
        ['CCITT Group 4, 300 dpi', fine, `/BitsPerComponent 1 /Filter /CCITTFaxDecode /DecodeParms << /K -1 /Columns ${fine.width} /Rows ${fine.height} >>`, () => group4(ink, fine.width, fine.height), ink.map((v) => (v ? 0 : 255))],
        ['JPEG 2000, 150 dpi in grey', coarse, '/BitsPerComponent 8 /Filter /JPXDecode', () => jpeg2000(coarse.grey, coarse.width, coarse.height), coarse.grey],
    ];
    for (const [name, { width, height }, dict, code, want] of kinds) {
        const data = code(), [opening, doc] = time(() => bro.pdf.open(scans(N, width, height, dict, data)));
        say(`${name} (${Math.round(data.length / 1024)} KB), open`, opening, N);
        say(`${name}, render at 150 dpi`, time(() => { for (let i = 1; i <= N; i++) doc.page(i).render(undefined, { scale: 150 / 72 }); })[0], N);
        say(`${name}, text`, time(() => { for (let i = 1; i <= N; i++) assert(doc.page(i).text() === '', 'a scan says nothing'); })[0], N);
        assert(doc.problems.length === 0, `${name}: ${doc.problems.join('; ')}`);
        // Sample for pixel what was coded, but for the seams of scaling.
        const image = doc.page(1).render(undefined, { width }), rows = Math.min(height, image.height);
        let off = 0, n = 0;
        for (let y = 0; y < rows; y += 7) for (let x = 0; x < width; x += 3, n++) if (Math.abs(image.data[(y * image.width + x) * 4] - want[y * width + x]) > 64) off++;
        assert(image.width === width && off < n * 0.02, `${name}: ${off} of ${n} samples are not what was coded`);
        doc.close();
    }
}
