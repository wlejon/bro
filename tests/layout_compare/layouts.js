// Random small layouts, the same for a seed in any engine: flow, flex, grid, or
// all of them mixed. No text, so no font has a say.
//   makeLayout(seed, kind)    { s: styles, kids: [...] }
//   buildLayout(tree)         its element
//   measureLayouts(trees)     for each, [x, y, width, height] of every element,
//                             in a block 300 by 200
function rng(seed) {
  let s = (seed * 2654435761) >>> 0 || 1;
  return () => { s ^= s << 13; s >>>= 0; s ^= s >>> 17; s ^= s << 5; s >>>= 0; return s / 4294967296; };
}
function makeLayout(seed, kind) {
  const r = rng(seed), int = (a, b) => a + Math.floor(r() * (b - a + 1)), pick = (...a) => a[int(0, a.length - 1)], maybe = (p, f) => { if (r() < p) f(); };
  const len = (a, b) => int(a / 5, b / 5) * 5 + 'px';
  let count = 0;
  const node = (depth, parent) => {
    const s = {}, me = { s, kids: [] }; count++;
    s['box-sizing'] = pick('content-box', 'border-box');
    const leaf = depth >= 3 || count > 9 || r() < 0.35;
    const display = leaf ? (parent === 'flow' ? pick('block', 'block', 'inline-block') : 'block') : pick(...(kind === 'flow' ? ['block', 'block', 'inline-block', 'flow-root'] : kind === 'flex' ? ['flex', 'flex', 'inline-flex', 'block'] : kind === 'grid' ? ['grid', 'grid', 'inline-grid', 'block'] : ['block', 'flex', 'grid', 'inline-block', 'flow-root']));
    s.display = display;
    if (leaf ? r() < 0.8 : r() < 0.45) s.width = r() < 0.25 ? pick('25%', '50%', '100%', '120%') : len(10, 150);
    if (leaf ? r() < 0.8 : r() < 0.3) s.height = r() < 0.15 ? pick('50%', '100%') : len(10, 90);
    maybe(0.12, () => s['min-width'] = r() < 0.3 ? '40%' : len(20, 120)); maybe(0.12, () => s['max-width'] = r() < 0.3 ? '60%' : len(30, 140));
    maybe(0.1, () => s['min-height'] = len(10, 80)); maybe(0.1, () => s['max-height'] = len(20, 90));
    maybe(0.35, () => s.margin = [0, 0, 0, 0].map(() => r() < 0.1 ? 'auto' : r() < 0.12 ? '-10px' : r() < 0.4 ? '0' : len(5, 25)).join(' '));
    maybe(0.25, () => s.padding = [0, 0, 0, 0].map(() => r() < 0.1 ? '5%' : r() < 0.4 ? '0' : len(5, 15)).join(' '));
    maybe(0.2, () => s.border = pick(1, 3, 5) + 'px solid');
    maybe(0.08, () => s.overflow = 'hidden');
    maybe(0.05, () => s['aspect-ratio'] = pick('1', '2 / 1', '1 / 2'));
    if (parent === 'flow' && (kind === 'flow' || kind === 'mix')) { maybe(0.18, () => s.float = pick('left', 'right')); maybe(0.1, () => s.clear = pick('left', 'right', 'both')); }
    maybe(kind === 'mix' ? 0.15 : 0.05, () => { s.position = pick('relative', 'absolute'); for (const e of ['left', 'top', 'right', 'bottom']) maybe(0.4, () => s[e] = r() < 0.2 ? '10%' : len(0, 30)); });
    if (parent === 'flex') { maybe(0.5, () => s.flex = pick('1', '2', '0 0 auto', '1 1 auto', '1 1 40px', '0 1 100px', 'none', '1 0 0px')); maybe(0.15, () => s['align-self'] = pick('center', 'flex-end', 'stretch', 'flex-start', 'baseline')); maybe(0.1, () => s.order = pick(-1, 1)); }
    if (parent === 'grid') { maybe(0.25, () => s['grid-column'] = pick('1', '2', 'span 2', '1 / 3', '2 / span 2', '1 / -1')); maybe(0.15, () => s['grid-row'] = pick('1', '2', 'span 2')); maybe(0.12, () => s['justify-self'] = pick('center', 'end', 'start', 'stretch')); maybe(0.12, () => s['align-self'] = pick('center', 'end', 'start', 'stretch')); }
    if (/flex/.test(display)) { s['flex-direction'] = pick('row', 'row', 'column', 'row-reverse', 'column-reverse'); maybe(0.35, () => s['flex-wrap'] = pick('wrap', 'wrap', 'wrap-reverse')); maybe(0.4, () => s['justify-content'] = pick('center', 'flex-end', 'space-between', 'space-around', 'space-evenly')); maybe(0.4, () => s['align-items'] = pick('center', 'flex-end', 'flex-start', 'baseline')); maybe(0.2, () => s['align-content'] = pick('center', 'flex-end', 'space-between', 'flex-start')); maybe(0.3, () => s.gap = pick('5px', '10px 5px', '5%')); }
    if (/grid/.test(display)) { maybe(0.8, () => s['grid-template-columns'] = pick('1fr 1fr', '50px 1fr', 'auto auto', 'repeat(3, 1fr)', '1fr 2fr', 'minmax(30px, 1fr) auto', '25% 1fr', 'min-content 1fr', 'repeat(auto-fill, 60px)', 'repeat(auto-fit, minmax(50px, 1fr))', 'fit-content(60px) 1fr')); maybe(0.4, () => s['grid-template-rows'] = pick('40px auto', '1fr 1fr', 'auto 30px', 'minmax(20px, auto) 1fr')); maybe(0.3, () => s['grid-auto-flow'] = pick('column', 'row dense')); maybe(0.2, () => s['grid-auto-rows'] = pick('30px', '1fr', 'minmax(10px, auto)')); maybe(0.3, () => s.gap = pick('5px', '10px 5px')); maybe(0.3, () => s['justify-content'] = pick('center', 'end', 'space-between')); maybe(0.25, () => s['align-content'] = pick('center', 'end', 'space-between')); maybe(0.2, () => s['justify-items'] = pick('center', 'end', 'start')); maybe(0.2, () => s['align-items'] = pick('center', 'end', 'start')); }
    if (!leaf) for (let n = int(1, 4); n > 0 && count < 11; n--) me.kids.push(node(depth + 1, /flex/.test(display) ? 'flex' : /grid/.test(display) ? 'grid' : 'flow'));
    return me;
  };
  const tree = node(0, 'flow');
  if (tree.s.display === 'block' && !tree.kids.length) tree.kids.push(node(1, 'flow'));
  return tree;
}
function buildLayout(tree) { const e = document.createElement('div'); e.style.cssText = Object.entries(tree.s).map(([k, v]) => k + ':' + v).join(';'); for (const k of tree.kids) e.appendChild(buildLayout(k)); return e; }
function measureLayouts(trees) {
  const out = [], host = document.createElement('div'); document.body.appendChild(host);
  for (let at = 0; at < trees.length; at += 100) {
    host.textContent = '';
    const roots = trees.slice(at, at + 100).map((t) => { const c = document.createElement('div'); c.style.cssText = 'position:absolute;left:0;top:0;width:300px;height:200px;font-size:0;line-height:0;box-sizing:content-box;margin:0;padding:0;border:0'; c.appendChild(buildLayout(t)); host.appendChild(c); return c; });
    for (const c of roots) { const o = c.getBoundingClientRect(); out.push([...c.querySelectorAll('*')].map((e) => { const b = e.getBoundingClientRect(); return [b.x - o.x, b.y - o.y, b.width, b.height].map((v) => Math.round(v * 100) / 100); })); }
  }
  host.remove(); return out;
}
