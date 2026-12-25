// Figures as drawings (docs/pdf-read-api.js): written as SVG with their text as
// text, and charts read back into the numbers they were drawn from.

function pdf(contents) {
    const stream = `<< /Length ${contents.length} >>\nstream\n${contents}\nendstream`, objects = [
        '<< /Type /Catalog /Pages 2 0 R >>',
        '<< /Type /Pages /Kids [4 0 R] /Count 1 /MediaBox [0 0 400 500] >>',
        '<< /Type /Font /Subtype /Type1 /BaseFont /Helvetica /Encoding /WinAnsiEncoding >>',
        '<< /Type /Page /Parent 2 0 R /Contents 5 0 R /Resources << /Font << /F1 3 0 R >> >> >>', stream];
    let out = '%PDF-1.7\n';
    const at = [];
    objects.forEach((o, i) => { at.push(out.length); out += `${i + 1} 0 obj\n${o}\nendobj\n`; });
    const start = out.length;
    out += `xref\n0 ${objects.length + 1}\n0000000000 65535 f \n${at.map((a) => `${String(a).padStart(10, '0')} 00000 n \n`).join('')}`;
    out += `trailer\n<< /Size ${objects.length + 1} /Root 1 0 R >>\nstartxref\n${start}\n%%EOF\n`;
    return bro.pdf.open(Uint8Array.from(out, (c) => c.charCodeAt(0)));
}
const text = (x, y, s, size = 7) => `BT /F1 ${size} Tf 1 0 0 1 ${x} ${y} Tm (${s}) Tj ET\n`;
const middle = (x, y, s) => text(x - s.length * 1.95, y, s);   // a digit of 7 points is 3.9 wide
const ending = (x, y, s) => text((x - s.replace(',', '').length * 3.892 - (s.includes(',') ? 1.946 : 0)).toFixed(3), y, s);
const line = (points) => `${points.map(([x, y], i) => `${x} ${y} ${i ? 'l' : 'm'}`).join(' ')} S\n`;
const body = Array.from({ length: 4 }, (_, i) => text(40, 460 - i * 12, 'some words that fill the body of this small paper and go on for a while', 10)).join('');
const close = (a, b, by) => Math.abs(a - b) <= by;

// ── Two lines with a legend, on axes from 0 to 40 and from 0 to 1,000 ──
{
    const X = (v) => 80 + v * 5, Y = (v) => 200 + v * 0.15;
    const one = [[0, 100], [10, 400], [20, 350], [30, 800], [40, 900]], two = [[0, 900], [10, 700], [20, 500], [30, 450], [40, 120]];
    let c = `${body}0 G 0.5 w 80 200 200 150 re S\n`;
    for (const v of [0, 10, 20, 30, 40]) c += line([[X(v), 200], [X(v), 196]]) + middle(X(v), 187, String(v));
    for (const v of [0, 250, 500, 750, 1000]) c += line([[80, Y(v)], [76, Y(v)]]) + ending(73, Y(v) - 2.5, v === 1000 ? '1,000' : String(v));
    c += `1 w 1 0 0 RG ${line(one.map(([x, y]) => [X(x), Y(y)]))}0 0 1 RG ${line(two.map(([x, y]) => [X(x), Y(y)]))}`;
    c += `1 0 0 RG ${line([[120, 340], [140, 340]])}0 0 1 RG ${line([[120, 330], [140, 330]])}`;
    c += text(144, 337.5, 'Copper') + text(144, 327.5, 'Tin') + middle(180, 175, 'Hours') + text(80, 155, 'Figure 1: Two metals.', 10);
    const doc = pdf(c), figures = doc.figures();
    assert(figures.length === 1 && figures[0].caption === 'Figure 1: Two metals.', JSON.stringify(figures));
    const chart = figures[0].chart();
    assert(chart && chart.x.scale === 'linear' && chart.y.scale === 'linear' && chart.y.to === 1000 && chart.x.title === 'Hours', JSON.stringify(chart));
    assert(chart.series.length === 2, JSON.stringify(chart.series));
    for (const [name, color, want] of [['Copper', '#ff0000', one], ['Tin', '#0000ff', two]]) {
        const s = chart.series.find((v) => v.name === name);
        assert(s && s.type === 'line' && s.color === color && s.points.length === 5, `${name}: ${JSON.stringify(chart.series)}`);
        s.points.forEach(([x, y], i) => assert(close(x, want[i][0], 0.1) && close(y, want[i][1], 2), `${name}: ${JSON.stringify(s.points)}`));
    }
    const svg = figures[0].svg();
    assert(svg.startsWith('<svg xmlns="http://www.w3.org/2000/svg"') && svg.includes('<title>Figure 1: Two metals.</title>') && svg.includes('>Copper</text>') && svg.includes('stroke="#ff0000"'), svg.slice(0, 2000));
    assert(!svg.includes('some words'), 'only what is in the figure');
    // It is a drawing that can be shown.
    const holder = document.createElement('div');
    holder.innerHTML = svg;
    assert(holder.querySelectorAll('path').length >= 14 && holder.querySelector('text'), 'its shapes are there');
}

// ── Bars over names ──
{
    const Y = (v) => 200 + v * 1.5, names = ['Iron', 'Zinc', 'Lead'], values = [30, 80, 55];
    let c = `${body}0 G 0.5 w ${line([[80, 200], [280, 200]])}${line([[80, 200], [80, 350]])}`;
    for (const v of [0, 50, 100]) c += line([[80, Y(v)], [76, Y(v)]]) + ending(73, Y(v) - 2.5, String(v));
    names.forEach((n, i) => { c += `0.2 0.6 0.2 rg ${95 + i * 60} 200 40 ${values[i] * 1.5} re f 0 g ${text(108 + i * 60, 188, n)}`; });
    const chart = pdf(c + text(80, 160, 'Figure 2: Three metals.', 10)).figures()[0].chart();
    assert(chart && chart.x.scale === 'names' && chart.x.names.join() === names.join(), JSON.stringify(chart));
    const [s] = chart.series;
    assert(chart.series.length === 1 && s.type === 'bars' && s.points.every(([n, v], i) => n === names[i] && close(v, values[i], 0.3)), JSON.stringify(chart.series));
}

// ── A drawing that is no chart ──
{
    const c = `${body}0.8 0.2 0.2 rg 100 220 60 80 re f 0 0.3 0.8 rg 170 220 m 260 220 l 215 320 l h f\n${text(80, 190, 'Figure 3: A box and a tent.', 10)}`;
    const [figure] = pdf(c).figures();
    assert(figure.chart() === null, JSON.stringify(figure.chart()));
    assert((figure.svg().match(/<path/g) || []).length === 2, figure.svg());
}
