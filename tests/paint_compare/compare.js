// Draws random small pictures here and in Chrome, and shows where they differ,
// each cut down to a smallest one that does. From the repo's root:
//
//   bro-headless --no-gpu --width 1200 --height 2000 --grant files,spawn tests/test_app tests/paint_compare/compare.js -- [options]
//     --count N     pictures of each kind (200)
//     --from N      the first seed (1)
//     --kind K      box, effect, stack or mix; all four without it
//     --show N      how many to cut down and show (20)
//     --out DIR     where the last pictures of both are kept (the temporary folder)
//   CHROME names the browser where it is not in its usual place.
// A pixel differs where no neighbour of the other picture's is near it, so the
// smoothing of an edge does not count; a picture, where several pixels do.
const fs = require('fs'), path = require('path'), os = require('os');
const { spawnSync } = require('child_process');

const source = fs.readFileSync(path.join(process.cwd(), 'tests/paint_compare/paints.js'), 'utf8');
const { makePaint, placePaints, kCellW, kCellH, kCols } =
  new Function(source + '; return { makePaint, placePaints, kCellW, kCellH, kCols };')();

const args = scriptArgs;
const option = (name, otherwise) => { const i = args.indexOf('--' + name); return i < 0 ? otherwise : args[i + 1]; };
const count = +option('count', 200), from = +option('from', 1), show = +option('show', 20);
const kinds = option('kind', '') ? [option('kind', '')] : ['box', 'effect', 'stack', 'mix'];
const kNear = 14, kPixels = 8, kPerPage = 200, kWidth = kCellW * kCols, kHeight = kPerPage / kCols * kCellH;
if (innerWidth < kWidth || innerHeight < kHeight) throw new Error(`run with --width ${kWidth} --height ${kHeight}`);

const chrome = process.env.CHROME || [
  'C:/Program Files/Google/Chrome/Application/chrome.exe',
  '/Applications/Google Chrome.app/Contents/MacOS/Google Chrome',
  '/usr/bin/google-chrome', '/usr/bin/google-chrome-stable', '/usr/bin/chromium',
].find((p) => fs.existsSync(p));
if (!chrome) throw new Error('no Chrome found: set CHROME');

const scratch = path.resolve(option('out', path.join(os.tmpdir(), 'bro-paint-compare'))).replaceAll('\\', '/');
fs.mkdirSync(scratch, { recursive: true });

async function inChrome(trees) {
  const page = scratch + '/page.html', shot = scratch + '/chrome.png';
  fs.writeFileSync(page, `<!DOCTYPE html><html><body style="margin:0;background:#fff"><script>${source}
    placePaints(${JSON.stringify(trees)}, document.body);</script></body></html>`);
  if (fs.existsSync(shot)) fs.unlinkSync(shot);
  const run = spawnSync(chrome, ['--headless=new', '--disable-gpu', '--no-first-run', '--hide-scrollbars', '--force-device-scale-factor=1',
    '--force-color-profile=srgb', `--user-data-dir=${scratch}/profile`, `--window-size=${kWidth},${kHeight}`, `--screenshot=${shot}`,
    `file://${scratch[0] === '/' ? '' : '/'}${page}`], { encoding: 'utf8', maxBuffer: 1 << 28 });
  if (!fs.existsSync(shot)) throw new Error('Chrome gave no picture: ' + run.stderr);
  const bitmap = await createImageBitmap(new Blob([fs.readFileSync(shot)], { type: 'image/png' }));
  const canvas = new OffscreenCanvas(bitmap.width, bitmap.height), ctx = canvas.getContext('2d');
  ctx.drawImage(bitmap, 0, 0);
  return ctx.getImageData(0, 0, bitmap.width, bitmap.height);
}

const holder = document.createElement('div');
holder.style.cssText = `position:fixed;left:0;top:0;width:${kWidth}px;height:${kHeight}px;background:#fff;z-index:1000`;
document.body.appendChild(holder);
function here(trees) {
  holder.replaceChildren();
  placePaints(trees, holder);
  flush();
  screenshot(scratch + '/bro.png');
  return getPixels(0, 0, kWidth, kHeight);
}

// How many of a cell's pixels differ, by how much at most, and where that is.
function cellDiffers(a, b, k) {
  const x0 = (k % kCols) * kCellW, y0 = Math.floor(k / kCols) * kCellH;
  const far = (p, q, x, y) => {
    let worst = 0;
    for (let c = 0; c < 3; ++c) {
      const v = p.data[(y * p.width + x) * 4 + c];
      let lo = 255, hi = 0;
      for (let j = Math.max(y0, y - 1); j <= Math.min(y0 + kCellH - 1, y + 1); ++j)
        for (let i = Math.max(x0, x - 1); i <= Math.min(x0 + kCellW - 1, x + 1); ++i) {
          const w = q.data[(j * q.width + i) * 4 + c];
          if (w < lo) lo = w;
          if (w > hi) hi = w;
        }
      worst = Math.max(worst, lo - v, v - hi);
    }
    return worst;
  };
  let pixels = 0, most = 0, at = null;
  for (let y = y0; y < y0 + kCellH; ++y) for (let x = x0; x < x0 + kCellW; ++x) {
    const p = (y * a.width + x) * 4, q = (y * b.width + x) * 4;
    if (Math.abs(a.data[p] - b.data[q]) <= kNear && Math.abs(a.data[p + 1] - b.data[q + 1]) <= kNear && Math.abs(a.data[p + 2] - b.data[q + 2]) <= kNear) continue;
    const d = Math.max(far(a, b, x, y), far(b, a, x, y));
    if (d <= kNear) continue;
    ++pixels;
    if (d > most) { most = d; at = [x - x0, y - y0, [...a.data.slice(p, p + 3)], [...b.data.slice(q, q + 3)]]; }
  }
  return pixels >= kPixels ? { pixels, most, at } : null;
}

async function compare(trees) {
  const out = [];
  for (let i = 0; i < trees.length; i += kPerPage) {
    const page = trees.slice(i, i + kPerPage), a = here(page), b = await inChrome(page);
    page.forEach((_, k) => out.push(cellDiffers(a, b, k)));
  }
  return out;
}

const copy = (tree) => JSON.parse(JSON.stringify(tree));
const size = (tree) => tree.kids.reduce((n, kid) => n + size(kid), 1);
const text = (tree) => '<' + Object.entries(tree.s).filter(([k, v]) => k !== 'position' && !(k === 'box-sizing' && v === 'content-box')).map(([k, v]) => k + ':' + v).join('; ') +
  (tree.kids.length ? '>[' + tree.kids.map(text).join(' ') + ']' : '>');

// What a tree is with one thing less.
function smaller(tree) {
  const out = [], paths = [];
  (function walk(node, at) { paths.push(at); node.kids.forEach((kid, i) => walk(kid, [...at, i])); })(tree, []);
  const find = (root, at) => at.reduce((node, i) => node.kids[i], root);
  const change = (at, f) => { const c = copy(tree); f(find(c, at)); out.push(c); };
  for (const at of paths) if (at.length) {
    change(at.slice(0, -1), (node) => node.kids.splice(at.at(-1), 1));
    if (find(tree, at).kids.length) change(at.slice(0, -1), (node) => node.kids.splice(at.at(-1), 1, ...node.kids[at.at(-1)].kids));
  }
  for (const at of paths) if (at.length) for (const key of Object.keys(find(tree, at).s))
    if (!['position', 'box-sizing', 'left', 'top', 'width', 'height'].includes(key)) change(at, (node) => { delete node.s[key]; });
  return out;
}

async function main() {
  const cases = kinds.flatMap((kind) => Array.from({ length: count }, (_, i) => ({ kind, seed: from + i, tree: makePaint(from + i, kind) })));
  const found = await compare(cases.map((c) => c.tree));
  const wrong = cases.filter((_, i) => found[i]);
  console.log(`${wrong.length} of ${cases.length} differ:`, kinds.map((k) => `${k} ${wrong.filter((c) => c.kind === k).length}`).join(', '));
  const shrinking = wrong.sort((a, b) => size(a.tree) - size(b.tree)).slice(0, show).map((c) => ({ ...c, done: false }));
  while (shrinking.some((c) => !c.done)) {
    const tries = shrinking.flatMap((c) => (c.done ? [] : smaller(c.tree).map((tree) => ({ c, tree }))));
    const differs = await compare(tries.map((t) => t.tree)), next = new Map();
    tries.forEach(({ c, tree }, i) => { if (!next.has(c) && differs[i]) next.set(c, tree); });
    for (const c of shrinking) if (next.has(c)) c.tree = next.get(c); else c.done = true;
  }
  if (!shrinking.length) return;
  const last = await compare(shrinking.map((c) => c.tree));
  shrinking.forEach((c, i) => {
    const d = last[i];
    console.log(`${c.kind} ${c.seed}: ${c.tree.kids.map(text).join(' ')}` + (d ? `\n  ${d.pixels} pixels, most at ${d.at[0]},${d.at[1]}: bro ${d.at[2]}, chrome ${d.at[3]}` : ''));
  });
}
let finished = false, failure = null;
main().catch((e) => { failure = e; }).finally(() => { finished = true; });
assert(waitUntil(() => finished, 600000), 'finished');
if (failure) throw failure;
