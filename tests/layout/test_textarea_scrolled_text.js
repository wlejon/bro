// A textarea with more text than it has room for shows it, whatever its overflow is, and shows
// another part of it when it is scrolled.
document.body.innerHTML = '<style>body { margin: 0; background: #fff; } textarea { display: block; width: 300px; height: 120px; padding: 4px; border: 0; background: #fff; color: #000; font: 14px/20px monospace; white-space: pre; }</style><textarea></textarea>';
const area = document.querySelector('textarea'), file = require('path').join(require('os').tmpdir(), `bro-textarea-${process.pid}.png`);
// Lines of A at the top and of blanks under them, so that what is scrolled to is seen.
const text = [...Array.from({ length: 60 }, () => 'AAAAAAAAAA'), ...Array.from({ length: 60 }, () => ' ')].join('\n');

function dark() {
    flush();
    screenshot(file);
    const { pixels, width } = bro.image.decodeOriented(new Uint8Array(require('fs').readFileSync(file)));
    let n = 0;
    for (let y = 0; y < 128; y++) for (let x = 0; x < 290; x++) if (pixels[4 * (y * width + x)] < 128) n++;
    return n;
}
for (const overflow of ['visible', 'auto', 'scroll', 'hidden']) {
    area.style.overflow = overflow;
    area.value = text;
    area.scrollTop = 0;
    const top = dark();
    assert(top > 200, `overflow ${overflow}: the first lines are there (${top} dark pixels)`);
    area.scrollTop = 1e6;
    const end = dark();
    assert(area.scrollTop > 1000 && end < 20, `overflow ${overflow}: scrolled to its end, ${area.scrollTop}, it has none of them (${end})`);
}
require('fs').rmSync(file, { force: true });
