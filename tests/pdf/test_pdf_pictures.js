// Pictures in a PDF (docs/pdf-read-api.js) in formats that nothing here writes:
// JPEG 2000, after the example in its standard (T.800 J.10; the last two bytes of
// its first code block were worked out by hand from the samples), and a JBIG2 one coded
// with Huffman tables, whose symbol is the one of its standard's example (T.88 H).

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

// A page of ten points to a pixel, with the picture all over it; its greys, row by row.
function greys(hex, w, h, dict) {
    const data = hex.replace(/\s+/g, '') + '>', doc = bro.pdf.open(pdf([
        '<< /Type /Catalog /Pages 2 0 R >>',
        `<< /Type /Pages /Kids [3 0 R] /Count 1 /MediaBox [0 0 ${w * 10} ${h * 10}] >>`,
        '<< /Type /Page /Parent 2 0 R /Contents 4 0 R /Resources << /XObject << /P 5 0 R >> >> >>',
        stream(`${w * 10} 0 0 ${h * 10} 0 0 cm /P Do`),
        stream(data, `/Type /XObject /Subtype /Image /Width ${w} /Height ${h} ${dict}`),
    ]));
    const image = doc.page(1).render(), rows = [];
    for (let y = 0; y < h; y++) rows.push(Array.from({ length: w }, (_, x) => image.data[((y * 10 + 5) * image.width + x * 10 + 5) * 4]));
    assert(doc.problems.length === 0, doc.problems.join('; '));
    return rows;
}

// ── JPEG 2000: one column of nine samples, one level of the 5/3 wavelet ──
{
    const codestream = `FF4F
        FF51 0029 0000 00000001 00000009 00000000 00000000 00000001 00000009 00000000 00000000 0001 07 01 01
        FF5C 0007 40 40 48 48 50
        FF52 000C 00 00 0001 00 01 03 03 00 01
        FF90 000A 0000 0000001E 00 01 FF93
        C7D4 0C 018F0DC87580
        C07C2180 0FB176
        FFD9`;
    const want = [101, 103, 104, 105, 96, 97, 96, 102, 109].join();
    for (const dict of ['/ColorSpace /DeviceGray', '']) {
        const got = greys(codestream, 1, 9, `/Filter [/ASCIIHexDecode /JPXDecode] ${dict}`).join();
        assert(got === want, `JPEG 2000: ${got}`);
    }
}

// ── JBIG2: a symbol in a Huffman-coded dictionary, put twice into a line of text ──
{
    const dictionary = '00000000 00 01 00 00000018  0001 00000001 00000001 E9CBF400 26AF04BFF0782FE0 0040';
    const text = `00000001 06 20 00 01 0000002E
        00000010 00000008 00000000 00000000 00
        0011 0000 00000002
        01${'00'.repeat(17)}
        002804`;
    const rows = greys(dictionary + text, 16, 8, '/Filter [/ASCIIHexDecode /JBIG2Decode] /ColorSpace /DeviceGray /BitsPerComponent 1');
    const seen = rows.map((r) => r.map((v) => (v < 128 ? '#' : '.')).join(''));
    assert(seen[0] === '.####....####...', `the first row: ${seen.join(' ')}`);
    for (const r of seen) assert(r.slice(1, 6) === r.slice(9, 14) && /^\.$/.test(r[0]) && r.slice(6, 9) === '...' && r.slice(14) === '..', `two that are alike: ${seen.join(' ')}`);
    assert(seen.every((r) => r[1] === '#'), `its stem: ${seen.join(' ')}`);
}
