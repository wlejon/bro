// The signs of sheet music as outlines, in staff spaces with y up, named as in
// SMuFL. These are bro's own, made of pen strokes that swell and of filled
// curves. A SMuFL font of the user's may stand in for them: then a sign is its
// character, and its size comes from the font's metadata.
(function () {
'use strict';
const K = globalThis.__bro_score;
const f2 = (v) => Math.round(v * 1000) / 1000;

/** A path being built: absolute commands only, so it scales by its numbers. */
class Pen {
    constructor() { this.d = []; this.box = [Infinity, Infinity, -Infinity, -Infinity]; }
    see(x, y) { const b = this.box; if (x < b[0]) b[0] = x; if (y < b[1]) b[1] = y; if (x > b[2]) b[2] = x; if (y > b[3]) b[3] = y; }
    M(x, y) { this.see(x, y); this.d.push(['M', x, y]); return this; }
    L(...p) { for (let i = 0; i < p.length; i += 2) { this.see(p[i], p[i + 1]); this.d.push(['L', p[i], p[i + 1]]); } return this; }
    C(...p) { for (let i = 0; i < p.length; i += 6) { this.see(p[i + 4], p[i + 5]); this.d.push(['C', ...p.slice(i, i + 6)]); } return this; }
    Z() { this.d.push(['Z']); return this; }
    /** Corners, always run the way the ovals and strokes are, so that shapes that overlap add up. */
    poly(...p) {
        let area = 0;
        const n = p.length;
        for (let i = 0; i < n; i += 2) area += p[i] * p[(i + 3) % n] - p[(i + 2) % n] * p[i + 1];
        const q = [];
        for (let i = 0; i < n; i += 2) { if (area >= 0) q.push(p[i], p[i + 1]); else q.unshift(p[i], p[i + 1]); }
        this.M(q[0], q[1]);
        this.L(...q.slice(2));
        return this.Z();
    }
    /** An ellipse, turned by `turn` degrees; `hole` runs it the other way. */
    oval(cx, cy, rx, ry, turn, hole) {
        const a = (turn || 0) * Math.PI / 180, c = Math.cos(a), s = Math.sin(a), k = 0.5523, sign = hole ? -1 : 1;
        const at = (x, y) => [cx + x * rx * c - y * ry * sign * s, cy + x * rx * s + y * ry * sign * c];
        const q = [[1, 0], [1, k], [k, 1], [0, 1], [-k, 1], [-1, k], [-1, 0], [-1, -k], [-k, -1], [0, -1], [k, -1], [1, -k], [1, 0]].map((p) => at(p[0], p[1]));
        this.M(...q[0]);
        for (let i = 1; i < 13; i += 3) this.C(...q[i], ...q[i + 1], ...q[i + 2]);
        // The farthest reach of a turned ellipse.
        const ex = Math.hypot(rx * c, ry * s), ey = Math.hypot(rx * s, ry * c);
        this.see(cx - ex, cy - ey);
        this.see(cx + ex, cy + ey);
        return this.Z();
    }
    /** A stroke through [x, y, width] points, smooth, round where it is wide at an end. */
    stroke(points, caps) {
        const fine = [];
        const n = points.length, at = (i) => points[Math.max(0, Math.min(n - 1, i))];
        for (let i = 0; i < n - 1; i++) {
            const [a, b, c, d] = [at(i - 1), at(i), at(i + 1), at(i + 2)], steps = 8;
            for (let s = 0; s < steps; s++) {
                const t = s / steps, u = [0, 1, 2].map((k) => 0.5 * (2 * b[k] + (c[k] - a[k]) * t + (2 * a[k] - 5 * b[k] + 4 * c[k] - d[k]) * t * t + (3 * b[k] - a[k] - 3 * c[k] + d[k]) * t * t * t));
                fine.push(u);
            }
        }
        fine.push(at(n - 1));
        const left = [], right = [];
        fine.forEach((p, i) => {
            const a = fine[Math.max(0, i - 1)], b = fine[Math.min(fine.length - 1, i + 1)], l = Math.hypot(b[0] - a[0], b[1] - a[1]) || 1, w = Math.max(0.01, p[2]) / 2;
            const nx = -(b[1] - a[1]) / l * w, ny = (b[0] - a[0]) / l * w;
            left.push([p[0] + nx, p[1] + ny]);
            right.push([p[0] - nx, p[1] - ny]);
        });
        const all = right.concat(left.reverse());
        this.M(...all[0]);
        for (let i = 1; i < all.length; i++) this.L(...all[i]);
        this.Z();
        if (caps !== false) for (const p of [points[0], points[n - 1]]) if (p[2] > 0.09) this.oval(p[0], p[1], p[2] / 2, p[2] / 2, 0);
        return this;
    }
}

const GLYPHS = {};
/** `wide` stretches the drawing sideways. */
const glyph = (name, draw, wide) => {
    const p = new Pen(), k = wide || 1;
    draw(p);
    const d = p.d.map((c) => c.map((v, i) => (i % 2 ? v * k : v))), box = [p.box[0] * k, p.box[1], p.box[2] * k, p.box[3]];
    GLYPHS[name] = { d, box, width: box[2] - Math.min(0, box[0]) };
};

// ---- noteheads: a space high, and a black one 1.18 wide ------------------------------
glyph('noteheadBlack', (p) => p.oval(0.59, 0, 0.61, 0.473, 24));
glyph('noteheadHalf', (p) => { p.oval(0.59, 0, 0.61, 0.473, 24); p.oval(0.59, 0, 0.53, 0.25, 34, true); });
glyph('noteheadWhole', (p) => { p.oval(0.844, 0, 0.844, 0.5, 0); p.oval(0.844, 0, 0.36, 0.42, 28, true); });
glyph('noteheadDoubleWhole', (p) => { p.oval(1.15, 0, 0.85, 0.5, 0); p.oval(1.15, 0, 0.36, 0.42, 28, true); for (const x of [0, 0.17, 2.05, 2.22]) p.poly(x, -0.62, x + 0.08, -0.62, x + 0.08, 0.62, x, 0.62); });
glyph('noteheadXBlack', (p) => { p.poly(0, -0.42, 0.13, -0.5, 1.12, 0.42, 0.99, 0.5); p.poly(0, 0.42, 0.13, 0.5, 1.12, -0.42, 0.99, -0.5); });
glyph('noteheadCircleX', (p) => { p.oval(0.56, 0, 0.56, 0.5, 0); p.oval(0.56, 0, 0.45, 0.39, 0, true); p.poly(0.2, -0.3, 0.3, -0.37, 0.92, 0.3, 0.82, 0.37); p.poly(0.2, 0.3, 0.3, 0.37, 0.92, -0.3, 0.82, -0.37); });
glyph('noteheadDiamondBlack', (p) => p.poly(0, 0, 0.55, 0.5, 1.1, 0, 0.55, -0.5));
glyph('noteheadTriangleUpBlack', (p) => p.poly(0, -0.48, 1.12, -0.48, 0.56, 0.5));

// ---- clefs. The origin is on the line the clef names.
glyph('gClef', (p) => {
    // From the ball at the foot up the stem, round the top, down across it, and
    // about the line of G.
    p.stroke([[0.72, -2.1, 0.5], [0.78, -2.48, 0.2], [1.12, -2.62, 0.13], [1.5, -2.36, 0.14], [1.58, -1.9, 0.15], [1.42, -0.8, 0.14], [1.2, 0.9, 0.14], [1.02, 2.4, 0.13], [1.04, 3.3, 0.15], [1.28, 4.05, 0.2], [1.56, 4.3, 0.1]], false);
    p.oval(0.76, -2.12, 0.27, 0.27, 0);
    p.stroke([[1.52, 4.36, 0.05], [1.72, 3.9, 0.2], [1.7, 3.2, 0.3], [1.3, 2.45, 0.34], [0.72, 1.75, 0.34], [0.26, 1.0, 0.36], [0.12, 0.2, 0.34], [0.36, -0.55, 0.24], [0.96, -0.98, 0.15], [1.68, -0.92, 0.18], [2.2, -0.45, 0.28], [2.28, 0.18, 0.34], [1.96, 0.76, 0.32], [1.42, 0.94, 0.26], [0.94, 0.7, 0.24], [0.76, 0.2, 0.2], [0.92, -0.26, 0.12], [1.24, -0.46, 0.05]], false);
}, 1.09);
glyph('fClef', (p) => {
    p.stroke([[0.36, 0.0, 0.5], [0.3, 0.42, 0.2], [0.6, 0.84, 0.13], [1.12, 0.94, 0.15], [1.66, 0.62, 0.34], [1.8, -0.06, 0.42], [1.5, -0.98, 0.34], [0.86, -1.86, 0.18], [0.02, -2.46, 0.04]], false);
    p.oval(0.42, 0.06, 0.31, 0.31, 0);
    p.oval(2.35, 0.5, 0.185, 0.2, 0);
    p.oval(2.35, -0.5, 0.185, 0.2, 0);
}, 1.08);
glyph('cClef', (p) => {
    p.poly(0, -2, 0.42, -2, 0.42, 2, 0, 2);
    p.poly(0.62, -2, 0.74, -2, 0.74, 2, 0.62, 2);
    for (const s of [1, -1]) {
        p.stroke([[0.72, 0, 0.1], [1.02, 0.28 * s, 0.13], [1.2, 0.72 * s, 0.05]]);
        p.stroke([[1.14, 0.62 * s, 0.05], [1.38, 0.4 * s, 0.12], [1.86, 0.46 * s, 0.24], [2.2, 0.98 * s, 0.42], [2.04, 1.66 * s, 0.3], [1.54, 1.96 * s, 0.14], [1.12, 1.76 * s, 0.14], [1.1, 1.46 * s, 0.2]], false);
        p.oval(1.2, 1.42 * s, 0.21, 0.24, 0);
    }
}, 1.15);
glyph('unpitchedPercussionClef1', (p) => { p.poly(0, -1, 0.42, -1, 0.42, 1, 0, 1); p.poly(0.72, -1, 1.14, -1, 1.14, 1, 0.72, 1); });

// ---- accidentals
glyph('accidentalSharp', (p) => {
    p.poly(0.24, -1.36, 0.34, -1.36, 0.34, 1.28, 0.24, 1.28);
    p.poly(0.64, -1.28, 0.74, -1.28, 0.74, 1.36, 0.64, 1.36);
    p.poly(0, 0.3, 0.98, 0.58, 0.98, 0.88, 0, 0.6);
    p.poly(0, -0.88, 0.98, -0.6, 0.98, -0.3, 0, -0.58);
});
glyph('accidentalFlat', (p) => {
    p.poly(0, -0.66, 0.11, -0.6, 0.11, 1.75, 0, 1.75);
    p.stroke([[0.06, 0.3, 0.06], [0.4, 0.5, 0.18], [0.68, 0.32, 0.28], [0.62, -0.06, 0.24], [0.06, -0.62, 0.07]], false);
}, 1.1);
glyph('accidentalNatural', (p) => {
    p.poly(0, -0.7, 0.1, -0.68, 0.1, 1.38, 0, 1.38);
    p.poly(0.56, -1.38, 0.66, -1.38, 0.66, 0.7, 0.56, 0.68);
    p.poly(0, 0.3, 0.66, 0.5, 0.66, 0.78, 0, 0.58);
    p.poly(0, -0.78, 0.66, -0.58, 0.66, -0.3, 0, -0.5);
});
glyph('accidentalDoubleSharp', (p) => {
    p.poly(0.06, -0.4, 0.16, -0.5, 0.94, 0.4, 0.84, 0.5);
    p.poly(0.06, 0.4, 0.16, 0.5, 0.94, -0.4, 0.84, -0.5);
    for (const [x, y] of [[0, 0.24], [0.74, 0.24], [0, -0.5], [0.74, -0.5]]) p.poly(x, y, x + 0.26, y, x + 0.26, y + 0.26, x, y + 0.26);
});
glyph('accidentalDoubleFlat', (p) => {
    for (const x of [0, 0.74]) {
        p.poly(x, -0.66, x + 0.11, -0.6, x + 0.11, 1.75, x, 1.75);
        p.stroke([[x + 0.06, 0.3, 0.06], [x + 0.36, 0.5, 0.18], [x + 0.62, 0.32, 0.26], [x + 0.56, -0.06, 0.22], [x + 0.06, -0.62, 0.07]], false);
    }
}, 1.1);

// ---- rests. The origin is the middle line.
glyph('restDoubleWhole', (p) => p.poly(0, 0, 0.6, 0, 0.6, 1, 0, 1));
glyph('restWhole', (p) => p.poly(0, 0.46, 1.16, 0.46, 1.16, 1, 0, 1));
glyph('restHalf', (p) => p.poly(0, 0, 1.16, 0, 1.16, 0.54, 0, 0.54));
glyph('restQuarter', (p) => p.M(0.28, 1.5).C(0.5, 1.24, 0.78, 0.94, 1.02, 0.6).C(0.78, 0.36, 0.7, 0.2, 0.72, 0.02).C(0.76, -0.22, 0.9, -0.44, 1.08, -0.72).C(0.86, -0.62, 0.62, -0.6, 0.5, -0.74).C(0.36, -0.94, 0.46, -1.24, 0.72, -1.48)
    .C(0.3, -1.3, 0.06, -1.0, 0.1, -0.7).C(0.14, -0.42, 0.42, -0.34, 0.72, -0.44).C(0.5, -0.2, 0.28, 0.06, 0.06, 0.3).C(0.34, 0.5, 0.48, 0.72, 0.46, 0.94).C(0.44, 1.16, 0.34, 1.32, 0.28, 1.5).Z());
function flaggedRest(name, count) {
    glyph(name, (p) => {
        const top = 0.5 + Math.max(0, count - 2), lean = 0.26;
        const foot = top - 0.5 - count - 0.02;
        const slant = (y) => 0.98 + (y - top) * lean + Math.max(0, count - 1) * 0.1;
        for (let i = 0; i < count; i++) {
            const y = top - i, x = slant(y) - 0.78;
            p.oval(x, y, 0.21, 0.21, 0);
            p.stroke([[x - 0.02, y - 0.12, 0.16], [x + 0.3, y - 0.22, 0.12], [slant(y + 0.02) - 0.02, y + 0.12, 0.08]], false);
        }
        const a = slant(top + 0.16), b = slant(foot);
        p.poly(a - 0.06, top + 0.16, a + 0.06, top + 0.16, b + 0.07, foot, b - 0.07, foot);
    });
}
['rest8th', 'rest16th', 'rest32nd', 'rest64th', 'rest128th'].forEach((n, i) => flaggedRest(n, i + 1));

// ---- flags. The origin is the stem's end; they hang to its right.
function flags(name, count, up) {
    glyph(name, (p) => {
        const s = up ? 1 : -1;
        for (let i = 0; i < count; i++) {
            const y = (v) => s * (v - i * 0.78);
            // One alone is 3.2 long; of two the lower ends as far down, on the same stem.
            const long = count === 1 ? 1.1 : i === count - 1 ? 0.84 : 0.74;
            p.M(-0.04, y(0)).C(0.04, y(-0.62), 0.42, y(-0.9 * long), 0.78, y(-1.4 * long)).C(1.02, y(-1.78 * long), 1.0, y(-2.3 * long), 0.72, y(-2.92 * long))
                .C(0.86, y(-2.3 * long), 0.8, y(-1.84 * long), 0.52, y(-1.5 * long)).C(0.32, y(-1.24 * long), 0.1, y(-1.06), -0.04, y(-1.0)).Z();
        }
    });
}
['8th', '16th', '32nd', '64th', '128th'].forEach((n, i) => { flags(`flag${n}Up`, i + 1, true); flags(`flag${n}Down`, i + 1, false); });

// ---- time signatures: figures two spaces high, about their own middle.
const FIGURES = [
    (p) => { p.oval(0.72, 0, 0.72, 1, 0); p.oval(0.72, 0, 0.32, 0.86, 0, true); },
    (p) => { p.poly(0.42, -0.86, 0.86, -0.86, 0.86, 1, 0.66, 1, 0.04, 0.5, 0.1, 0.36, 0.42, 0.52); p.poly(0.1, -1, 1.16, -1, 1.16, -0.86, 0.1, -0.86); },
    (p) => { p.oval(0.36, 0.42, 0.25, 0.25, 0); p.stroke([[0.18, 0.5, 0.1], [0.36, 0.84, 0.14], [0.76, 0.9, 0.2], [1.06, 0.52, 0.42], [0.86, 0.06, 0.34], [0.4, -0.42, 0.2], [0.12, -0.86, 0.12]], false); p.stroke([[0.1, -0.86, 0.16], [0.42, -0.68, 0.28], [0.86, -0.84, 0.3], [1.22, -0.72, 0.14], [1.3, -0.4, 0.05]], false); },
    (p) => { p.oval(0.32, 0.56, 0.22, 0.22, 0); p.oval(0.3, -0.56, 0.24, 0.24, 0); p.stroke([[0.16, 0.62, 0.08], [0.4, 0.9, 0.14], [0.8, 0.86, 0.26], [0.98, 0.5, 0.38], [0.8, 0.14, 0.2], [0.44, 0.04, 0.12]], false); p.stroke([[0.44, 0.04, 0.12], [0.86, -0.04, 0.2], [1.1, -0.46, 0.42], [0.82, -0.86, 0.24], [0.4, -0.92, 0.14], [0.12, -0.62, 0.08]], false); },
    (p) => { p.poly(0.02, -0.5, 1.4, -0.5, 1.4, -0.3, 0.26, -0.3, 0.9, 1, 0.5, 1, 0.02, -0.34); p.poly(0.74, -0.86, 1.12, -0.86, 1.12, 0.34, 0.74, 0.02); p.poly(0.52, -1, 1.32, -1, 1.32, -0.86, 0.52, -0.86); },
    (p) => { p.poly(0.16, 1, 1.12, 0.96, 1.0, 0.6, 0.3, 0.62, 0.3, 0.06, 0.16, 0.06); p.oval(0.32, -0.56, 0.24, 0.24, 0); p.stroke([[0.22, 0.1, 0.1], [0.62, 0.32, 0.2], [1.06, -0.1, 0.42], [0.92, -0.72, 0.32], [0.5, -0.94, 0.14], [0.14, -0.62, 0.08]], false); },
    (p) => { p.stroke([[1.12, 0.7, 0.1], [0.86, 0.92, 0.14], [0.46, 0.7, 0.26], [0.24, 0.0, 0.42], [0.42, -0.72, 0.28], [0.74, -0.92, 0.15], [1.06, -0.68, 0.28], [1.1, -0.3, 0.34], [0.82, 0.04, 0.16], [0.46, -0.14, 0.12]], false); p.oval(1.04, 0.56, 0.21, 0.21, 0); },
    (p) => { p.poly(0.06, 1, 0.2, 1, 0.2, 0.82, 0.2, 0.36, 0.06, 0.3); p.stroke([[0.14, 0.62, 0.2], [0.44, 0.84, 0.3], [0.84, 0.64, 0.28], [1.2, 0.94, 0.1]], false); p.poly(1.24, 1, 1.24, 0.82, 0.92, 0.1, 0.84, -1, 0.42, -1, 0.5, -0.3, 1.04, 0.7); },
    (p) => { p.oval(0.66, 0.48, 0.5, 0.5, 0); p.oval(0.66, 0.5, 0.26, 0.36, 24, true); p.oval(0.66, -0.46, 0.62, 0.54, 0); p.oval(0.66, -0.48, 0.3, 0.38, 24, true); },
    (p) => { p.stroke([[0.18, -0.7, 0.1], [0.44, -0.92, 0.14], [0.84, -0.7, 0.26], [1.06, 0.0, 0.42], [0.88, 0.72, 0.28], [0.56, 0.92, 0.15], [0.24, 0.68, 0.28], [0.2, 0.3, 0.34], [0.48, -0.04, 0.16], [0.84, 0.14, 0.12]], false); p.oval(0.26, -0.56, 0.21, 0.21, 0); },
];
FIGURES.forEach((draw, i) => glyph(`timeSig${i}`, draw, 1.16));
glyph('timeSigCommon', (p) => { p.stroke([[1.5, 0.52, 0.16], [1.2, 0.9, 0.13], [0.72, 0.88, 0.2], [0.28, 0.4, 0.4], [0.24, -0.34, 0.4], [0.66, -0.88, 0.2], [1.2, -0.9, 0.12], [1.6, -0.46, 0.06]], false); p.oval(1.4, 0.44, 0.24, 0.24, 0); });
glyph('timeSigCutCommon', (p) => { for (const c of GLYPHS.timeSigCommon.d) { p.d.push(c); } p.see(0, -1); p.see(1.66, 1); p.poly(0.86, -1.46, 0.98, -1.46, 0.98, 1.46, 0.86, 1.46); });
glyph('timeSigPlus', (p) => { p.poly(0, -0.09, 0.8, -0.09, 0.8, 0.09, 0, 0.09); p.poly(0.31, -0.4, 0.49, -0.4, 0.49, 0.4, 0.31, 0.4); });

// ---- touches, holds, ornaments. About their middle in x; standing on y 0 or
// hanging from it as they go above or below.
glyph('augmentationDot', (p) => p.oval(0.2, 0, 0.2, 0.2, 0));
glyph('articStaccatoAbove', (p) => p.oval(0, 0.18, 0.18, 0.18, 0));
glyph('articTenutoAbove', (p) => p.poly(-0.67, 0, 0.67, 0, 0.67, 0.19, -0.67, 0.19));
glyph('articAccentAbove', (p) => { p.poly(-0.66, 0.0, -0.66, 0.14, 0.4, 0.44, 0.7, 0.44, 0.7, 0.4); p.poly(-0.66, 0.88, -0.66, 0.74, 0.4, 0.44, 0.7, 0.44, 0.7, 0.48); });
glyph('articMarcatoAbove', (p) => { p.poly(-0.46, 0, -0.32, 0, 0.04, 0.8, 0.0, 1.06); p.poly(0.46, 0, 0.2, 0, -0.08, 0.72, 0.0, 1.06); });
glyph('articStaccatissimoAbove', (p) => p.poly(-0.06, 0, 0.06, 0, 0.2, 0.9, -0.2, 0.9));
glyph('fermataAbove', (p) => { p.M(-1.3, 0).C(-1.24, 0.92, -0.66, 1.36, 0, 1.36).C(0.66, 1.36, 1.24, 0.92, 1.3, 0).L(1.2, 0).C(1.06, 0.66, 0.6, 1.02, 0, 1.02).C(-0.6, 1.02, -1.06, 0.66, -1.2, 0).Z(); p.oval(0, 0.24, 0.225, 0.21, 0); }, 0.93);
glyph('ornamentTrill', (p) => {
    p.stroke([[-0.62, 1.5, 0.08], [-0.78, 0.8, 0.2], [-0.84, 0.3, 0.2], [-0.66, 0.06, 0.13], [-0.36, 0.2, 0.06]], false);
    p.stroke([[-1.1, 0.92, 0.05], [-0.7, 0.98, 0.1], [-0.2, 1.02, 0.12], [0.02, 0.94, 0.14]], false);
    p.stroke([[0.06, 1.0, 0.18], [-0.04, 0.5, 0.18], [-0.12, 0.04, 0.16]], false);
    p.stroke([[-0.02, 0.6, 0.06], [0.2, 0.92, 0.12], [0.5, 0.98, 0.2]], false);
    p.oval(0.5, 0.88, 0.12, 0.12, 0);
});
const wave = (p, bumps) => { const pts = []; for (let i = 0; i <= bumps * 2; i++) pts.push([-bumps * 0.42 + i * 0.42, i % 2 ? 0.66 : 0.12, i % 2 ? 0.16 : 0.16]); p.stroke(pts, false); for (let i = 0; i < bumps; i++) { const x = -bumps * 0.42 + i * 0.84; p.poly(x + 0.02, 0.02, x + 0.2, 0.02, x + 0.52, 0.72, x + 0.34, 0.8); } };
glyph('ornamentShortTrill', (p) => wave(p, 2));
glyph('ornamentMordent', (p) => { wave(p, 2); p.poly(-0.05, -0.32, 0.05, -0.32, 0.05, 1.12, -0.05, 1.12); });
glyph('ornamentTurn', (p) => { p.stroke([[-0.62, 0.16, 0.06], [-0.94, 0.3, 0.12], [-0.86, 0.68, 0.16], [-0.48, 0.74, 0.18], [0, 0.46, 0.26], [0.48, 0.18, 0.18], [0.86, 0.24, 0.16], [0.94, 0.62, 0.12], [0.62, 0.76, 0.06]], false); p.oval(-0.68, 0.24, 0.13, 0.13, 0); p.oval(0.68, 0.68, 0.13, 0.13, 0); });
glyph('ornamentTurnInverted', (p) => { p.stroke([[-0.62, 0.76, 0.06], [-0.94, 0.62, 0.12], [-0.86, 0.24, 0.16], [-0.48, 0.18, 0.18], [0, 0.46, 0.26], [0.48, 0.74, 0.18], [0.86, 0.68, 0.16], [0.94, 0.3, 0.12], [0.62, 0.16, 0.06]], false); p.oval(-0.68, 0.68, 0.13, 0.13, 0); p.oval(0.68, 0.24, 0.13, 0.13, 0); });
glyph('stringsUpBow', (p) => { p.poly(-0.42, 1.5, -0.3, 1.5, 0.02, 0.32, 0.02, 0); p.poly(0.42, 1.5, 0.3, 1.5, -0.02, 0.32, -0.02, 0); });
glyph('stringsDownBow', (p) => { p.poly(-0.56, 0, -0.46, 0, -0.46, 1.1, -0.56, 1.1); p.poly(0.46, 0, 0.56, 0, 0.56, 1.1, 0.46, 1.1); p.poly(-0.56, 0.72, 0.56, 0.72, 0.56, 1.14, -0.56, 1.14); });
glyph('stringsHarmonic', (p) => { p.oval(0, 0.3, 0.3, 0.3, 0); p.oval(0, 0.3, 0.2, 0.2, 0, true); });
glyph('breathMarkComma', (p) => { p.oval(0, 0.6, 0.2, 0.2, 0); p.stroke([[0.1, 0.64, 0.2], [0.14, 0.34, 0.14], [-0.12, 0, 0.03]], false); });
glyph('segno', (p) => {
    p.stroke([[0.62, 2.1, 0.1], [0.2, 2.52, 0.16], [-0.36, 2.4, 0.26], [-0.56, 1.94, 0.3], [-0.2, 1.5, 0.36], [0.3, 1.14, 0.36], [0.6, 0.72, 0.3], [0.4, 0.26, 0.26], [-0.16, 0.12, 0.16], [-0.6, 0.52, 0.1]], false);
    p.oval(0.56, 2.04, 0.17, 0.17, 0); p.oval(-0.54, 0.6, 0.17, 0.17, 0);
    p.poly(-0.86, 0.1, -0.72, 0.1, 0.86, 2.56, 0.72, 2.56);
    p.oval(-0.78, 1.16, 0.15, 0.15, 0); p.oval(0.8, 1.5, 0.15, 0.15, 0);
});
glyph('coda', (p) => { p.oval(0, 1.3, 0.78, 1, 0); p.oval(0, 1.3, 0.46, 0.88, 0, true); p.poly(-1.14, 1.24, 1.14, 1.24, 1.14, 1.36, -1.14, 1.36); p.poly(-0.06, -0.04, 0.06, -0.04, 0.06, 2.64, -0.06, 2.64); });
glyph('keyboardPedalPed', (p) => {
    p.stroke([[0.1, 0.2, 0.06], [0.44, 0.1, 0.14], [0.62, 0.7, 0.24], [0.74, 1.5, 0.22]], false);
    p.stroke([[0.2, 1.1, 0.08], [0.3, 1.62, 0.12], [0.9, 1.86, 0.16], [1.42, 1.5, 0.28], [1.24, 0.98, 0.18], [0.76, 0.86, 0.08]], false);
    p.stroke([[1.3, 0.5, 0.06], [1.66, 0.7, 0.1], [1.72, 0.94, 0.12], [1.46, 0.96, 0.14], [1.32, 0.5, 0.18], [1.52, 0.12, 0.16], [1.96, 0.3, 0.06]], false);
    p.stroke([[2.62, 0.84, 0.08], [2.3, 0.94, 0.12], [2.06, 0.5, 0.2], [2.24, 0.12, 0.14], [2.6, 0.4, 0.08]], false);
    p.stroke([[2.5, 1.9, 0.06], [2.74, 1.2, 0.18], [2.66, 0.3, 0.18], [2.9, 0.12, 0.08]], false);
    p.oval(3.2, 0.16, 0.13, 0.13, 0);
});
glyph('keyboardPedalUp', (p) => { for (let i = 0; i < 8; i++) { const a = i * Math.PI / 4, c = Math.cos(a), s = Math.sin(a); p.stroke([[0.8 + c * 0.2, 0.8 + s * 0.2, 0.08], [0.8 + c * 0.7, 0.8 + s * 0.7, 0.14]], false); p.oval(0.8 + c * 0.68, 0.8 + s * 0.68, 0.13, 0.13, 0); } p.oval(0.8, 0.8, 0.26, 0.26, 0); p.oval(0.8, 0.8, 0.14, 0.14, 0, true); });

// ---- dynamics: broad letters that lean, set side by side.
const letter = (name, draw) => glyph(name, draw, 1.25);
letter('dynamicPiano', (p) => { p.stroke([[0.02, 0.84, 0.05], [0.3, 1.02, 0.14], [0.3, 0.6, 0.24], [0.02, -0.66, 0.2]], false); p.poly(-0.22, -0.72, 0.3, -0.72, 0.3, -0.64, -0.22, -0.64); p.stroke([[0.36, 0.7, 0.08], [0.7, 1.02, 0.16], [0.98, 0.74, 0.3], [0.84, 0.24, 0.26], [0.5, 0.0, 0.12], [0.24, 0.18, 0.08]], false); });
letter('dynamicMezzo', (p) => { p.stroke([[0, 0.8, 0.05], [0.2, 1.0, 0.12], [0.26, 0.76, 0.2], [0.1, 0, 0.2]], false); p.stroke([[0.22, 0.6, 0.06], [0.5, 1.0, 0.13], [0.68, 0.86, 0.22], [0.5, 0, 0.2]], false); p.stroke([[0.62, 0.6, 0.06], [0.9, 1.0, 0.13], [1.08, 0.84, 0.22], [0.94, 0.2, 0.2], [1.08, 0.02, 0.12], [1.34, 0.24, 0.05]], false); });
letter('dynamicForte', (p) => { p.stroke([[1.12, 1.4, 0.2], [0.94, 1.72, 0.1], [0.72, 1.56, 0.15], [0.56, 0.9, 0.24], [0.36, -0.1, 0.24], [0.14, -0.62, 0.15], [-0.14, -0.7, 0.09], [-0.28, -0.42, 0.18]], false); p.oval(1.06, 1.42, 0.13, 0.13, 0); p.oval(-0.22, -0.44, 0.13, 0.13, 0); p.poly(0.18, 0.88, 0.92, 0.88, 0.94, 1.0, 0.2, 1.0); });
letter('dynamicSforzando', (p) => { p.stroke([[0.62, 0.76, 0.08], [0.42, 0.98, 0.1], [0.16, 0.84, 0.16], [0.2, 0.62, 0.22], [0.48, 0.4, 0.24], [0.5, 0.14, 0.18], [0.24, 0.0, 0.1], [0, 0.2, 0.08]], false); p.oval(0.56, 0.76, 0.1, 0.1, 0); p.oval(0.06, 0.24, 0.1, 0.1, 0); });
letter('dynamicZ', (p) => { p.poly(0.1, 0.98, 0.72, 0.98, 0.72, 0.88, 0.2, 0.12, 0.7, 0.12, 0.7, 0, 0, 0, 0, 0.1, 0.52, 0.86, 0.1, 0.86); });
letter('dynamicRinforzando', (p) => { p.stroke([[0, 0.8, 0.05], [0.2, 1.0, 0.12], [0.26, 0.76, 0.22], [0.12, 0, 0.22]], false); p.stroke([[0.22, 0.56, 0.06], [0.46, 0.96, 0.12], [0.7, 0.94, 0.18]], false); p.oval(0.68, 0.86, 0.12, 0.12, 0); });
letter('dynamicNiente', (p) => { p.stroke([[0, 0.8, 0.05], [0.2, 1.0, 0.12], [0.26, 0.76, 0.2], [0.1, 0, 0.2]], false); p.stroke([[0.22, 0.6, 0.06], [0.52, 1.0, 0.13], [0.72, 0.84, 0.22], [0.58, 0.2, 0.2], [0.72, 0.02, 0.12], [0.98, 0.24, 0.05]], false); });
const DYNAMIC_LETTERS = { p: ['dynamicPiano', 1.28], m: ['dynamicMezzo', 1.72], f: ['dynamicForte', 1.1], s: ['dynamicSforzando', 0.9], z: ['dynamicZ', 1], r: ['dynamicRinforzando', 0.94], n: ['dynamicNiente', 1.28] };

// What a SMuFL font has for each of these names.
const SMUFL = {
    noteheadBlack: 0xe0a4, noteheadHalf: 0xe0a3, noteheadWhole: 0xe0a2, noteheadDoubleWhole: 0xe0a0, noteheadXBlack: 0xe0a9, noteheadCircleX: 0xe0b3, noteheadDiamondBlack: 0xe0db, noteheadTriangleUpBlack: 0xe0be,
    gClef: 0xe050, fClef: 0xe062, cClef: 0xe05c, unpitchedPercussionClef1: 0xe069, accidentalSharp: 0xe262, accidentalFlat: 0xe260, accidentalNatural: 0xe261, accidentalDoubleSharp: 0xe263, accidentalDoubleFlat: 0xe264,
    restDoubleWhole: 0xe4e2, restWhole: 0xe4e3, restHalf: 0xe4e4, restQuarter: 0xe4e5, rest8th: 0xe4e6, rest16th: 0xe4e7, rest32nd: 0xe4e8, rest64th: 0xe4e9, rest128th: 0xe4ea,
    flag8thUp: 0xe240, flag8thDown: 0xe241, flag16thUp: 0xe242, flag16thDown: 0xe243, flag32ndUp: 0xe244, flag32ndDown: 0xe245, flag64thUp: 0xe246, flag64thDown: 0xe247, flag128thUp: 0xe248, flag128thDown: 0xe249,
    timeSigCommon: 0xe08a, timeSigCutCommon: 0xe08b, timeSigPlus: 0xe08c, augmentationDot: 0xe1e7, articStaccatoAbove: 0xe4a2, articTenutoAbove: 0xe4a4, articAccentAbove: 0xe4a0, articMarcatoAbove: 0xe4ac, articStaccatissimoAbove: 0xe4a6,
    fermataAbove: 0xe4c0, ornamentTrill: 0xe566, ornamentShortTrill: 0xe56c, ornamentMordent: 0xe56d, ornamentTurn: 0xe567, ornamentTurnInverted: 0xe568, stringsUpBow: 0xe612, stringsDownBow: 0xe610, stringsHarmonic: 0xe614,
    breathMarkComma: 0xe4ce, segno: 0xe047, coda: 0xe048, keyboardPedalPed: 0xe650, keyboardPedalUp: 0xe655, dynamicPiano: 0xe520, dynamicMezzo: 0xe521, dynamicForte: 0xe522, dynamicRinforzando: 0xe523, dynamicSforzando: 0xe524, dynamicZ: 0xe525, dynamicNiente: 0xe526,
};
for (let i = 0; i < 10; i++) SMUFL[`timeSig${i}`] = 0xe080 + i;

/** The outline as SVG path data at (x, y) of a page whose y runs down, `s` units to a space. */
function pathText(name, x, y, s, flip) {
    const up = flip ? -1 : 1;
    let out = '';
    for (const c of GLYPHS[name].d) {
        out += c[0];
        for (let i = 1; i < c.length; i += 2) out += `${i > 1 ? ' ' : ''}${f2(x + c[i] * s)} ${f2(y - c[i + 1] * s * up)}`;
    }
    return out;
}

/** A font's own sizes over ours: {font: 'Bravura', metadata: bravura_metadata.json}. */
function metricsOf(options) {
    const meta = options && options.metadata, boxes = meta && meta.glyphBBoxes, widths = meta && meta.glyphAdvanceWidths;
    const font = options && options.font || null;
    // Ours of these stand about their middle, and a font's to the right of it;
    // and a font's whole rest hangs from the line it is put on.
    const centred = (name) => /^(artic|fermata|ornament|strings|breath|segno|coda)/.test(name);
    const own = (name) => { const b = font && boxes && boxes[name]; return b ? [b.bBoxSW[0], b.bBoxSW[1], b.bBoxNE[0], b.bBoxNE[1]] : null; };
    return {
        font,
        /** How far from ours a font's sign is put: [x, y], y up. */
        shift(name) {
            if (!font) return [0, 0];
            const b = own(name);
            return [centred(name) ? -(b ? (b[0] + b[2]) / 2 : (GLYPHS[name].box[2] - GLYPHS[name].box[0]) / 2) : 0, name === 'restWhole' ? 1 : 0];
        },
        box(name) { const b = own(name); if (!b) return GLYPHS[name].box; const [x, y] = this.shift(name); return [b[0] + x, b[1] + y, b[2] + x, b[3] + y]; },
        width(name) { return font && widths && widths[name] !== undefined ? widths[name] : this.box(name)[2]; },
    };
}

Object.assign(K, { GLYPHS, SMUFL, DYNAMIC_LETTERS, glyphPath: pathText, glyphMetrics: metricsOf });
})();
