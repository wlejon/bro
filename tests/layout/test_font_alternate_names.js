// A family that is not installed is tried under its alternate name, as Blink
// and WebKit do: Courier / Courier New, Times / Times New Roman, Helvetica /
// Arial. On Linux (fontconfig, no Microsoft or Adobe fonts) each pair lands on
// one metric-compatible face, Liberation Mono / Serif / Sans, as in Chromium;
// Phaser's default text font is 'Courier'.
const span = (family, text = 'abcdefghijMW iiii') => {
    const s = document.createElement('span');
    s.style.font = `16px ${family}`;
    s.textContent = text;
    document.body.appendChild(s);
    return s.getBoundingClientRect().width;
};
const ctx = document.createElement('canvas').getContext('2d');
const measure = (family, text = 'abcdefghijMW iiii') => { ctx.font = `16px ${family}`; return ctx.measureText(text).width; };
// The family fontconfig itself gives a name, or null when it cannot be asked.
const fcFamily = (name) => {
    try {
        const r = require('child_process').spawnSync('fc-match', ['-f', '%{family[0]}', name], { encoding: 'utf8' });
        return r.status === 0 ? r.stdout.trim() : null;
    } catch (_) { return null; }
};
if (navigator.platform.startsWith('Linux')) {
    for (const [a, b] of [['Courier', '"Courier New"'], ['Times', '"Times New Roman"'], ['Helvetica', 'Arial']]) {
        // With the URW base-35 fonts installed (Ghostscript's, common on
        // Debian), fontconfig gives Courier and Times faces of their own
        // (Nimbus Mono PS, Nimbus Roman), metric-compatible with the Liberation
        // faces Courier New and Times New Roman land on but not the same: then
        // the pair agrees to within 1%, not to the pixel.
        const own = fcFamily(a), other = fcFamily(b.replace(/"/g, ''));
        if (own && other && own !== other) {
            const near = (x, y) => Math.abs(x - y) <= 0.01 * Math.max(x, y);
            assert(near(span(a), span(b)), `${a} (${own}) lays out like ${b} (${other}): ${span(a)} vs ${span(b)}`);
            assert(near(measure(a), measure(b)), `${a} (${own}) measures like ${b} (${other}): ${measure(a)} vs ${measure(b)}`);
            continue;
        }
        assert(span(a) === span(b), `${a} lays out as ${b}: ${span(a)} vs ${span(b)}`);
        assert(measure(a) === measure(b), `${a} measures as ${b}: ${measure(a)} vs ${measure(b)}`);
    }
    assert(span('Courier', 'iiiiiiiiii') === span('Courier', 'MMMMMMMMMM'), 'Courier is a monospace face');
    assert(measure('Courier', 'iiiiiiiiii') === measure('Courier', 'MMMMMMMMMM'), 'Courier measures as monospace');
    assert(span('Courier') !== span('Menlo'), 'an unknown family is not monospace');
}
console.log('test_font_alternate_names: OK');
