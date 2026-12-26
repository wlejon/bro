// Lays random small pages out here and in Chrome, and shows where they differ,
// each cut down to a smallest one that does. From the repo's root:
//
//   bro-headless --no-gpu --grant files,spawn tests/test_app tests/layout_compare/compare.js -- [options]
//     --count N     pages of each kind (500)
//     --from N      the first seed (1)
//     --kind K      flow, flex, grid, mix or table; all five without it
//     --show N      how many to cut down and show (20)
//     --write N     write what Chrome gives for the first N seeds of each kind
//                   that agree to tests/layout/chromium_layouts.json, which
//                   tests/layout/test_chromium_layouts.js holds bro to
//   CHROME names the browser where it is not in its usual place.
const fs = require('fs'), path = require('path'), os = require('os');
const { spawnSync } = require('child_process');

const here = path.join(process.cwd(), 'tests/layout_compare');
const source = fs.readFileSync(path.join(here, 'layouts.js'), 'utf8');
const { makeLayout, measureLayouts } = new Function(source + '; return { makeLayout, measureLayouts };')();

const args = scriptArgs;
const option = (name, otherwise) => { const i = args.indexOf('--' + name); return i < 0 ? otherwise : args[i + 1]; };
const count = +option('count', 500), from = +option('from', 1), show = +option('show', 20), write = +option('write', 0);
const kinds = option('kind', '') ? [option('kind', '')] : ['flow', 'flex', 'grid', 'mix', 'table'];

const chrome = process.env.CHROME || [
  'C:/Program Files/Google/Chrome/Application/chrome.exe',
  '/Applications/Google Chrome.app/Contents/MacOS/Google Chrome',
  '/usr/bin/google-chrome', '/usr/bin/google-chrome-stable', '/usr/bin/chromium',
].find((p) => fs.existsSync(p));
if (!chrome) throw new Error('no Chrome found: set CHROME');

const scratch = path.join(os.tmpdir(), 'bro-layout-compare').replaceAll('\\', '/');
fs.mkdirSync(scratch, { recursive: true });

function inChrome(trees) {
  const page = scratch + '/page.html';
  fs.writeFileSync(page, `<!DOCTYPE html><html><body style="margin:0"><script>${source}
    const boxes = JSON.stringify(measureLayouts(${JSON.stringify(trees)}));
    document.body.innerHTML = ''; document.body.append('@@' + boxes + '@@');</script></body></html>`);
  const run = spawnSync(chrome, ['--headless=new', '--disable-gpu', '--no-first-run', `--user-data-dir=${scratch}/profile`,
    '--window-size=1920,1080', '--virtual-time-budget=20000', '--dump-dom', `file://${scratch[0] === '/' ? '' : '/'}${page}`],
    { encoding: 'utf8', maxBuffer: 1 << 28 });
  // (The page's own script has the marks too, though never next to a bracket.)
  const found = /@@(\[\[.*\]\])@@/.exec(run.stdout);
  if (!found) throw new Error('Chrome gave no boxes: ' + run.stderr);
  return JSON.parse(found[1]);
}

const differ = (a, b) => b.some((box, i) => box.some((v, k) => Math.abs(v - a[i][k]) > 0.6));
const both = (trees) => [measureLayouts(trees), inChrome(trees)];
const copy = (tree) => JSON.parse(JSON.stringify(tree));
const size = (tree) => tree.kids.reduce((n, kid) => n + size(kid), 1);
const text = (tree) => '<' + Object.entries(tree.s).map(([k, v]) => k + ':' + v).join('; ') +
  (tree.kids.length ? '>[' + tree.kids.map(text).join(' ') + ']' : '>');

// What a tree is with one thing less. The parts of a table stay in one.
const isPart = (tree) => tree.s.display.startsWith('table-');
function smaller(tree) {
  const out = [], paths = [];
  (function walk(node, at) { paths.push(at); node.kids.forEach((kid, i) => walk(kid, [...at, i])); })(tree, []);
  const find = (root, at) => at.reduce((node, i) => node.kids[i], root);
  const change = (at, f) => { const c = copy(tree); f(find(c, at)); out.push(c); };
  for (const at of paths) if (at.length) change(at.slice(0, -1), (node) => node.kids.splice(at.at(-1), 1));
  if (tree.kids.length === 1 && !isPart(tree.kids[0])) out.push(copy(tree.kids[0]));
  for (const at of paths) for (const [key, value] of Object.entries(find(tree, at).s)) {
    if (key === 'box-sizing') continue;
    if (key !== 'display') change(at, (node) => { delete node.s[key]; });
    else if (value !== 'block' && !isPart(find(tree, at)) && !find(tree, at).kids.some(isPart)) change(at, (node) => { node.s.display = 'block'; });
    if (key === 'margin' || key === 'padding') value.split(' ').forEach((v, i, all) => {
      if (v !== '0') change(at, (node) => { node.s[key] = all.map((side, j) => (j === i ? '0' : side)).join(' '); });
    });
  }
  return out;
}

const cases = kinds.flatMap((kind) => Array.from({ length: count }, (_, i) => ({ kind, seed: from + i, tree: makeLayout(from + i, kind) })));
const [ours, theirs] = both(cases.map((c) => c.tree));
const wrong = cases.filter((_, i) => differ(ours[i], theirs[i]));
console.log(`${wrong.length} of ${cases.length} differ:`, kinds.map((k) => `${k} ${wrong.filter((c) => c.kind === k).length}`).join(', '));

if (write) {
  const kept = kinds.flatMap((kind) => cases.map((c, i) => [c, i]).filter(([c, i]) => c.kind === kind && !differ(ours[i], theirs[i])).slice(0, write)
    .map(([c, i]) => JSON.stringify([c.kind, c.seed, theirs[i]])));
  fs.writeFileSync(path.join(process.cwd(), 'tests/layout/chromium_layouts.json'), '[\n' + kept.join(',\n') + '\n]\n');
  console.log(`wrote ${kept.length} layouts`);
}

let shrinking = wrong.sort((a, b) => size(a.tree) - size(b.tree)).slice(0, show).map((c) => ({ ...c, done: false }));
while (shrinking.some((c) => !c.done)) {
  const tries = shrinking.flatMap((c) => (c.done ? [] : smaller(c.tree).map((tree) => ({ c, tree }))));
  const [a, b] = both(tries.map((t) => t.tree));
  const next = new Map();
  tries.forEach(({ c, tree }, i) => { if (!next.has(c) && differ(a[i], b[i])) next.set(c, tree); });
  for (const c of shrinking) if (next.has(c)) c.tree = next.get(c); else c.done = true;
}
if (shrinking.length) {
  const [a, b] = both(shrinking.map((c) => c.tree)), seen = new Set();
  shrinking.forEach((c, i) => {
    if (seen.has(text(c.tree))) return;
    seen.add(text(c.tree));
    console.log(`${c.kind} ${c.seed}: ${text(c.tree)}\n  bro    ${JSON.stringify(a[i])}\n  chrome ${JSON.stringify(b[i])}`);
  });
}
