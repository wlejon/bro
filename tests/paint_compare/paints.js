// Random small pictures out of boxes, the same for a seed in any engine:
//   makePaint(seed, kind)          { s: styles, kids: [...] }
//     box     backgrounds, gradients, borders and rounded corners
//     effect  shadows, outlines, opacity, filters, clip-path, masks, blending
//     stack   boxes in boxes: transforms, z-index, overflow, opacity
//     mix     all of it
//   buildPaint(tree)               its element
//   placePaints(trees, holder)     each in a white cell of its own, kCols a row
// No text, so no font has a say; every box has a place and a size, so nor has
// layout.
const kCellW = 120, kCellH = 100, kCols = 10;
function makePaint(seed, kind) {
  let state = (seed * 2654435761 + kind.length * 977) >>> 0 || 1;
  const r = () => { state ^= state << 13; state >>>= 0; state ^= state >>> 17; state ^= state << 5; state >>>= 0; return state / 4294967296; };
  for (let i = 0; i < 4; ++i) r();
  const int = (a, b) => a + Math.floor(r() * (b - a + 1)), pick = (...a) => a[int(0, a.length - 1)], maybe = (p, f) => { if (r() < p) f(); };
  const color = () => pick('#e33', '#3a3', '#36d', '#fb0', '#222', '#0cc', '#c3c', 'rgba(200,0,0,0.5)', 'rgba(0,80,200,0.4)', 'rgba(0,0,0,0.25)');
  const stops = () => {
    const n = int(2, 4), out = Array.from({ length: n }, color);
    if (r() < 0.4) return out.map((c, i) => c + ' ' + Math.round(i * 100 / (n - 1)) + '%').join(', ');
    if (r() < 0.3) return out.map((c, i) => `${c} ${i * 8}px ${i * 8 + 8}px`).join(', ');
    if (r() < 0.2) return [out[0], 'transparent', ...out.slice(1)].join(', ');
    return out.join(', ');
  };
  const gradient = () => {
    const again = r() < 0.25 ? 'repeating-' : '', k = r();
    if (k < 0.5) return `${again}linear-gradient(${pick('0deg', '45deg', '90deg', '200deg', 'to right', 'to top left', 'to bottom right')}, ${stops()})`;
    if (k < 0.8) return `${again}radial-gradient(${pick('circle', 'ellipse', 'circle closest-side', 'farthest-side', '20px', '30px 15px', 'circle at 20% 30%', 'at right bottom')}, ${stops()})`;
    return `conic-gradient(${pick('from 0deg', 'from 45deg', 'at 30% 40%')}, ${stops().replace(/(\d+)px/g, '$1%')})`;
  };
  const radius = () => pick('4px', '10px', '50%', '20px 0', '30px 5px 12px 0', '40px / 15px', '200px', '10% 40%');
  const line = () => `${pick(1, 2, 3, 6, 10)}px ${pick('solid', 'solid', 'solid', 'double', 'inset', 'outset', 'groove', 'ridge')} ${color()}`;
  const place = (s, wide, high) => Object.assign(s, { position: 'absolute', left: int(-1, wide / 10) * 5 + 'px', top: int(-1, high / 10) * 5 + 'px', width: int(4, wide / 5) * 5 + 'px', height: int(3, high / 5) * 5 + 'px' });
  function dress(s) {
    maybe(0.75, () => s['background-color'] = color());
    maybe(0.4, () => {
      s['background-image'] = r() < 0.2 ? gradient() + ', ' + gradient() : gradient();
      maybe(0.4, () => s['background-size'] = pick('20px 20px', '50% 50%', '15px', 'auto 30%', '100% 10px', 'cover', '33px 17px'));
      maybe(0.4, () => s['background-position'] = pick('center', 'right bottom', '5px 7px', '25% 75%', 'right 4px top 6px'));
      maybe(0.4, () => s['background-repeat'] = pick('no-repeat', 'repeat-x', 'repeat-y', 'round', 'space'));
      maybe(0.25, () => s['background-origin'] = pick('border-box', 'content-box'));
    });
    maybe(0.2, () => s['background-clip'] = pick('padding-box', 'content-box'));
    maybe(0.2, () => s.padding = pick('5px', '3px 10px'));
    maybe(0.5, () => { if (r() < 0.5) s.border = line(); else for (const side of ['top', 'right', 'bottom', 'left']) maybe(0.6, () => s['border-' + side] = line()); });
    maybe(0.45, () => s['border-radius'] = radius());
  }
  function effects(s) {
    maybe(0.35, () => s['box-shadow'] = Array.from({ length: pick(1, 1, 2) }, () => `${pick('', '', 'inset ')}${int(-6, 6)}px ${int(-6, 6)}px ${pick(0, 0, 4, 12)}px ${pick(0, 0, 3, -4)}px ${color()}`).join(', '));
    maybe(0.15, () => { s.outline = `${pick(1, 3, 5)}px solid ${color()}`; maybe(0.5, () => s['outline-offset'] = pick('3px', '-6px')); });
    maybe(0.25, () => s.opacity = pick('0.3', '0.5', '0.8'));
    maybe(0.2, () => s.filter = pick('blur(2px)', 'brightness(1.5)', 'grayscale(1)', 'invert(1)', 'hue-rotate(90deg)', 'saturate(3)', 'sepia(0.7)', 'contrast(0.5)', 'opacity(0.4)', 'drop-shadow(4px 5px 0 #36d)', 'drop-shadow(-3px 3px 3px rgba(0,0,0,0.6))', 'blur(1px) invert(1)'));
    maybe(0.2, () => s['clip-path'] = pick('circle(40%)', 'circle(20px at 10px 20px)', 'ellipse(40% 30%)', 'inset(5px 10px)', 'inset(5px round 10px)', 'polygon(50% 0, 100% 100%, 0 100%)', 'polygon(0 0, 100% 0, 60% 50%, 100% 100%, 0 100%)'));
    maybe(0.12, () => s['mask-image'] = pick('linear-gradient(to right, black, transparent)', 'radial-gradient(circle, black 50%, transparent 50%)'));
    maybe(0.15, () => s['mix-blend-mode'] = pick('multiply', 'screen', 'overlay', 'difference', 'darken', 'color-dodge', 'hard-light', 'luminosity'));
    maybe(0.08, () => s['backdrop-filter'] = pick('invert(1)', 'grayscale(1)', 'brightness(0.5)'));
  }
  function stacking(s) {
    maybe(0.3, () => { s.transform = pick('rotate(20deg)', 'rotate(90deg)', 'scale(1.5)', 'scale(-1, 1)', 'translate(10px, -5px)', 'skewX(20deg)', 'rotate(-45deg) scale(0.7)', 'matrix(1, 0.3, 0, 1, 0, 0)', 'perspective(100px) rotateY(40deg)', 'translate(20%, 10%)'); maybe(0.3, () => s['transform-origin'] = pick('0 0', 'right bottom', '20% 80%')); });
    maybe(0.3, () => s['z-index'] = pick('-1', '0', '1', '2'));
    maybe(0.3, () => s.overflow = pick('hidden', 'hidden', 'clip'));
    maybe(0.12, () => s.visibility = pick('hidden', 'visible'));
    maybe(0.08, () => s.isolation = 'isolate');
  }
  function make(depth, wide, high) {
    const node = { s: place({ 'box-sizing': pick('border-box', 'content-box') }, wide, high), kids: [] }, s = node.s;
    if (kind === 'stack') { s['background-color'] = color(); maybe(0.3, () => s['border-radius'] = radius()); maybe(0.3, () => s.border = '3px solid ' + color()); maybe(0.2, () => s.opacity = '0.5'); } else dress(s);
    if (kind === 'effect' || kind === 'mix') effects(s);
    if (kind === 'stack' || kind === 'mix') stacking(s);
    const most = kind === 'box' ? 0 : kind === 'effect' ? 1 : 2;
    if (depth < most) for (let n = int(0, 2); n; --n) node.kids.push(make(depth + 1, parseInt(s.width), parseInt(s.height)));
    return node;
  }
  const root = { s: { position: 'absolute', left: '20px', top: '15px', width: '80px', height: '70px' }, kids: [] };
  for (let n = kind === 'box' ? 1 : int(1, 3); n; --n) root.kids.push(make(0, 80, 70));
  return root;
}
function buildPaint(tree) {
  const el = document.createElement('div');
  el.style.cssText = Object.entries(tree.s).map(([k, v]) => k + ':' + v).join(';');
  for (const kid of tree.kids) el.appendChild(buildPaint(kid));
  return el;
}
function placePaints(trees, holder) {
  trees.forEach((tree, i) => {
    const cell = document.createElement('div');
    cell.style.cssText = `position:absolute;isolation:isolate;overflow:hidden;background:#fff;width:${kCellW}px;height:${kCellH}px;left:${(i % kCols) * kCellW}px;top:${Math.floor(i / kCols) * kCellH}px`;
    cell.appendChild(buildPaint(tree));
    holder.appendChild(cell);
  });
}
