// Colours of a PDF (docs/pdf-read-api.js): ICC profiles by matrix and by tables,
// what plain CMYK is on the press a document names, rendering intents, black
// points and overprinting.

function pdf(objects) {
    let out = '%PDF-1.7\n';
    const at = [];
    objects.forEach((o, i) => { at.push(out.length); out += `${i + 1} 0 obj\n${o}\nendobj\n`; });
    const start = out.length;
    out += `xref\n0 ${objects.length + 1}\n0000000000 65535 f \n${at.map((a) => `${String(a).padStart(10, '0')} 00000 n \n`).join('')}`;
    out += `trailer\n<< /Size ${objects.length + 1} /Root 1 0 R >>\nstartxref\n${start}\n%%EOF\n`;
    return Uint8Array.from(out, (c) => c.charCodeAt(0));
}
const stream = (s, dict = '') => `<< /Length ${s.length} ${dict} >>\nstream\n${s}\nendstream`;

// ── Profiles, as strings of bytes ──
const u8 = (...v) => String.fromCharCode(...v);
const u16 = (...v) => v.map((x) => u8(x >> 8 & 255, x & 255)).join('');
const u32 = (...v) => v.map((x) => u16(x >>> 16, x & 65535)).join('');
const fixed = (...v) => v.map((x) => u32(Math.round(x * 65536) >>> 0)).join('');
const xyz = (...v) => 'XYZ ' + u32(0) + fixed(...v);
const gamma = (g) => 'curv' + u32(0, 1) + u16(Math.round(g * 256)) + u16(0);
function profile(space, pcs, tags) {
    const names = Object.keys(tags);
    let at = 132 + 12 * names.length, table = u32(names.length), data = '';
    for (const n of names) {
        table += n + u32(at + data.length, tags[n].length);
        data += tags[n];
        while (data.length & 3) data += '\0';
    }
    const head = u32(at + data.length) + u32(0) + u32(0x02400000) + 'prtr' + space + pcs;
    return head.padEnd(128, '\0') + table + data;
}
// Two to a side, Lab to 8 bits: the paper is white and each ink darkens it; all four are L* = 20.
function inks() {
    const line = Array.from({ length: 256 }, (_, i) => u8(i)).join('');
    let lut = 'mft1' + u32(0) + u8(4, 3, 2, 0) + fixed(1, 0, 0, 0, 1, 0, 0, 0, 1) + line.repeat(4);
    for (let i = 0; i < 16; i++) lut += u8(Math.round((100 - 20 * [8, 4, 2, 1].filter((b) => i & b).length) * 2.55), i === 4 ? 208 : 128, 128);
    return profile('CMYK', 'Lab ', { A2B1: lut + line.repeat(3), wtpt: xyz(0.7, 0.75, 0.6) });
}
const D65 = { r: [0.43607, 0.22249, 0.01392], g: [0.38515, 0.71687, 0.09708], b: [0.14307, 0.06061, 0.7141] };
const matrix = (r, g, b, curve) => profile('RGB ', 'XYZ ', { rXYZ: xyz(...r), gXYZ: xyz(...g), bXYZ: xyz(...b), rTRC: curve, gTRC: curve, bTRC: curve });

/** The colours of squares painted by `parts`, each over all of a page of 10 x 10. */
function shown(parts, { spaces = [], catalog = '', render = {}, states = '' } = {}) {
    const streams = spaces.map(([p, n]) => stream(p, `/N ${n}`));
    const doc = bro.pdf.open(pdf([
        `<< /Type /Catalog /Pages 2 0 R ${catalog} >>`,
        '<< /Type /Pages /Kids [3 0 R] /Count 1 /MediaBox [0 0 10 10] >>',
        `<< /Type /Page /Parent 2 0 R /Contents 4 0 R /Resources << /ExtGState << ${states} >> /ColorSpace << ${spaces.map((_, i) => `/C${i} [/ICCBased ${5 + i} 0 R]`).join(' ')} /Spot [/Separation /Gold /DeviceCMYK << /FunctionType 2 /Domain [0 1] /N 1 /C0 [0 0 0 0] /C1 [0 0 1 0] >>] >> >> >>`,
        stream(parts.map((p) => `${p} 0 0 10 10 re f`).join('\n')),
        ...streams,
    ]));
    const image = doc.page(1).render(null, render), i = (5 * image.width + 5) * 4;
    assert(doc.problems.length === 0, doc.problems.join('; '));
    return Array.from(image.data.slice(i, i + 3));
}
const near = (got, want, by, what) => assert(got.every((v, i) => Math.abs(v - want[i]) <= by), `${what}: ${got} for ${want}`);

// ── By a matrix ──
{
    const same = matrix(D65.r, D65.g, D65.b, gamma(2.2)), turned = matrix(D65.b, D65.g, D65.r, gamma(2.2)), linear = matrix(D65.r, D65.g, D65.b, 'curv' + u32(0, 0));
    near(shown(['/C0 cs 1 0 0 sc'], { spaces: [[same, 3]] }), [255, 0, 0], 3, 'red');
    near(shown(['/C0 cs 1 0 0 sc'], { spaces: [[turned, 3]] }), [0, 0, 255], 3, 'its first is blue');
    near(shown(['/C0 cs 0.2 0.2 0.2 sc'], { spaces: [[linear, 3]] }), [124, 124, 124], 2, 'light by its amount');
    near(shown(['/C0 cs 0.5 sc'], { spaces: [[profile('GRAY', 'XYZ ', { kTRC: gamma(1) }), 1]] }), [188, 188, 188], 2, 'a grey one');
    near(shown(['/C0 cs 1 0 0 sc'], { spaces: [['no profile at all', 3]] }), [255, 0, 0], 0, 'one that is damaged is taken as plain');
}

// ── By tables ──
{
    const spaces = [[inks(), 4]];
    near(shown(['/C0 cs 0 0 0 0 sc'], { spaces }), [255, 255, 255], 2, 'paper');
    near(shown(['/C0 cs 1 1 1 1 sc'], { spaces }), [0, 0, 0], 2, 'the darkest is black');
    near(shown(['/B gs /C0 cs 1 1 1 1 sc'], { spaces, states: '/B << /UseBlackPtComp /OFF >>' }), [48, 48, 48], 2, 'or as dark as it is');
    const [r, g, b] = shown(['/C0 cs 0 1 0 0 sc'], { spaces });
    assert(r > g + 80 && r > b, `magenta: ${[r, g, b]}`);
    const paper = shown(['/AbsoluteColorimetric ri /C0 cs 0 0 0 0 sc'], { spaces });
    assert(paper[1] < 235 && paper[1] > 200, `the paper's own colour: ${paper}`);
    near(shown(['/C0 cs 0 0 0 0 sc /AbsoluteColorimetric ri'], { spaces }), paper, 0, 'also when it is asked for afterwards');
    // Plain CMYK is that of the press.
    const catalog = '/OutputIntents [<< /Type /OutputIntent /S /GTS_PDFA1 /DestOutputProfile 5 0 R >>]';
    near(shown(['0 1 0 0 k'], { spaces, catalog }), [r, g, b], 0, 'as the press prints it');
    near(shown(['0 1 0 0 k'], { spaces }), [255, 0, 255], 0, 'and without one');
}

// ── Printed over ──
{
    const parts = ['0 0 1 0 k', '/O gs 1 0 0 0 k'], states = '/O << /op true /OPM 1 >>';
    near(shown(parts, { states }), [0, 255, 255], 0, 'cyan in the place of yellow');
    near(shown(parts, { states, render: { overprint: true } }), [0, 255, 0], 0, 'cyan over yellow');
    near(shown(parts, { states, catalog: '/OutputIntents [<< /S /GTS_PDFX >>]' }), [0, 255, 0], 0, 'as in a document for a press');
    near(shown(['1 0 0 0 k', '/O gs /Spot cs 1 sc'], { states, render: { overprint: true } }), [0, 255, 0], 0, 'a spot colour over cyan');
}
