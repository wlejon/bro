// Lines one CSS px wide are all there when their box is drawn smaller, and
// look alike wherever they fall between the pixels.

document.body.style.margin = '0';
document.body.innerHTML = `
  <style>
    .at { position: absolute; left: 10px; transform-origin: 0 0; transform: scale(0.6484); }
    table { border-collapse: collapse; }
    td { border: 1px solid #000; width: 101px; height: 30px; padding: 0; }
    i { position: absolute; background: #000; width: 1px; height: 40px; top: 0; }
  </style>
  <div class="at" style="top: 10px"><table><tr><td><td><td><td><td><tr><td><td><td><td><td></table></div>
  <div class="at" style="top: 80px">${[0, 101, 203, 305, 407].map((x) => `<i style="left: ${x}px"></i>`).join('')}</div>`;
flush();

screenshot('tests/out/thin_lines.png');
const { width, pixels } = bro.image.decodeOriented('tests/out/thin_lines.png');
const lines = (y) => Array.from({ length: 420 }, (_, x) => pixels[4 * (y * width + x)]).filter((v) => v < 250);
for (const [name, y, count] of [['a table', 25, 6], ['boxes', 90, 5]]) {
    const seen = lines(y);
    assert(seen.length === count, `${name}: ${count} lines, one pixel each, not ${seen}`);
    assert(Math.max(...seen) - Math.min(...seen) < 8, `${name}: they look alike: ${seen}`);
}
console.log('thin lines: passed');
