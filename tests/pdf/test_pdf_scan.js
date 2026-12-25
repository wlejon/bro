// A scan made better to read (docs/pdf-read-api.js): turned straight and rid of
// its specks. The scan is a page of rows of bars, as words look from afar.

function scan(degrees, specks) {
    const w = 600, h = 800, bits = new Uint8Array(w / 8 * h).fill(255);
    const ink = (x, y) => { if (x >= 0 && y >= 0 && x < w && y < h) bits[y * w / 8 + (x >> 3)] &= ~(0x80 >> (x & 7)); };
    const s = Math.sin(degrees * Math.PI / 180), c = Math.cos(degrees * Math.PI / 180);
    for (let y = 0; y < h; y++) for (let x = 0; x < w; x++) {
        const u = 300 + (x - 300) * c + (y - 400) * s, v = 400 - (x - 300) * s + (y - 400) * c;   // where it was before it was turned
        if (u > 80 && u < 520 && v > 100 && v < 600 && v % 20 < 8 && u % 47 < 38) ink(x, y);
    }
    for (const [x, y] of specks) ink(x, y);
    const picture = Array.from(bits, (b) => b.toString(16).padStart(2, '0')).join('') + '>';
    const objects = [
        '<< /Type /Catalog /Pages 2 0 R >>', '<< /Type /Pages /Kids [3 0 R] /Count 1 /MediaBox [0 0 300 400] >>',
        '<< /Type /Page /Parent 2 0 R /Contents 4 0 R /Resources << /XObject << /P 5 0 R >> >> >>',
        '<< /Length 28 >>\nstream\n300 0 0 400 0 0 cm /P Do    \nendstream',
        `<< /Type /XObject /Subtype /Image /Width ${w} /Height ${h} /ColorSpace /DeviceGray /BitsPerComponent 1 /Filter /ASCIIHexDecode /Length ${picture.length} >>\nstream\n${picture}\nendstream`];
    let out = '%PDF-1.7\n';
    const at = [];
    objects.forEach((o, i) => { at.push(out.length); out += `${i + 1} 0 obj\n${o}\nendobj\n`; });
    const start = out.length;
    out += `xref\n0 6\n0000000000 65535 f \n${at.map((a) => `${String(a).padStart(10, '0')} 00000 n \n`).join('')}trailer\n<< /Size 6 /Root 1 0 R >>\nstartxref\n${start}\n%%EOF\n`;
    return bro.pdf.open(Uint8Array.from(out, (v) => v.charCodeAt(0))).page(1);
}

{
    const page = scan(3, [[200, 700], [420, 740]]);
    assert(Math.abs(page.skew() - 3) < 0.3, `turned by ${page.skew()}`);
    const dark = (image, x, y) => image.data[(y * image.width + x) * 4] < 128;
    const plain = page.render(null, { scale: 2 }), clean = page.render(null, { scale: 2, straighten: true, despeckle: true });
    assert(dark(plain, 200, 700) && dark(plain, 420, 740), 'the specks are there');
    // Between the lines there is only paper now, and on them ink.
    let between = 0, on = 0;
    for (let x = 90; x < 510; x++) {
        if (dark(clean, x, 294)) between++;
        if (dark(clean, x, 304)) on++;
    }
    assert(between === 0 && on > 250, `${between} between the lines, ${on} on them`);
    let left = 0;
    for (let y = 640; y < 800; y++) for (let x = 0; x < 600; x++) if (dark(clean, x, y)) left++;
    assert(left === 0, `${left} dark pixels under the text`);
    assert(scan(0, []).skew() === 0, 'a straight one is left alone');
}
