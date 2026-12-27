// Small layouts of blocks, floats, flex, grid and tables come out as they do in
// Chromium, whose boxes are in chromium_layouts.json (written by
// tests/layout_compare/compare.js, which also looks for others that do not).
const fs = require('fs'), path = require('path');
// (A headless script has no __dirname: tests/ is looked for from the cwd up.)
let root = process.cwd();
while (!fs.existsSync(path.join(root, 'tests/layout_compare/layouts.js')) && path.dirname(root) !== root) root = path.dirname(root);
const read = (name) => fs.readFileSync(path.join(root, 'tests', name), 'utf8');
const { makeLayout, measureLayouts } = new Function(read('layout_compare/layouts.js') + '; return { makeLayout, measureLayouts };')();
const recorded = JSON.parse(read('layout/chromium_layouts.json'));
const measured = measureLayouts(recorded.map(([kind, seed]) => makeLayout(seed, kind)));
recorded.forEach(([kind, seed, boxes], i) => {
    const same = boxes.every((box, j) => box.every((v, k) => Math.abs(v - measured[i][j][k]) <= 0.6));
    assert(same, `${kind} ${seed}: ${JSON.stringify(makeLayout(seed, kind))}\n  is     ${JSON.stringify(measured[i])}\n  not    ${JSON.stringify(boxes)}`);
});
console.log(`test_chromium_layouts OK (${recorded.length} layouts)`);
