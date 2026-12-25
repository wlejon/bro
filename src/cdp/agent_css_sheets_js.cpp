// The agent's style sheets: a sheet's text as it was written, read into rules
// and declarations that know where they stand in it, which is what an elements
// panel shows and edits; and the rules that apply to a tree as the page is.

#include "cdp/agent_js.h"

namespace bro::cdp {

const char* const kAgentCssText = R"JS(
// ---- reading CSS ----------------------------------------------------------

// The index past the comment, string or escape at i; i when there is none.
function pastToken(t, i) {
  const c = t[i];
  if (c === '/' && t[i + 1] === '*') {
    const end = t.indexOf('*/', i + 2);
    return end < 0 ? t.length : end + 2;
  }
  if (c === '"' || c === "'") {
    let j = i + 1;
    while (j < t.length && t[j] !== c && t[j] !== '\n') j += t[j] === '\\' ? 2 : 1;
    return Math.min(j + 1, t.length);
  }
  return c === '\\' ? Math.min(i + 2, t.length) : i;
}

// The first of the characters `stops` from i on that is in no bracket; `end`
// when there is none.
function scanTo(t, i, end, stops) {
  let depth = 0;
  while (i < end) {
    const next = pastToken(t, i);
    if (next !== i) { i = next; continue; }
    const c = t[i];
    if (depth === 0 && stops.includes(c)) return i;
    if (c === '(' || c === '[' || c === '{') depth++;
    else if ((c === ')' || c === ']' || c === '}') && depth > 0) depth--;
    i++;
  }
  return end;
}

const withoutComments = (text) => (text.includes('/*') ? text.replace(/\/\*[^]*?(\*\/|$)/g, ' ') : text);

function readDeclaration(text, from, to, disabled) {
  const plain = withoutComments(text), colon = plain.indexOf(':');
  const value = plain.slice(colon + 1).trim(), bare = value.replace(/\s*!\s*important$/i, '');
  return { decl: true, from, to, name: plain.slice(0, colon).trim(), value: bare, important: bare !== value, disabled };
}

// What stands in t between i and end: declarations (one in a comment is a
// disabled one), statements, and rules, which have items of their own.
function readItems(t, i, end) {
  const items = [];
  while (i < end) {
    if (/[\s;}]/.test(t[i])) { i++; continue; }
    if (t[i] === '/' && t[i + 1] === '*') {
      const next = Math.min(pastToken(t, i), end), inner = t.slice(i + 2, next - 2);
      if (/^\s*[-\w]+\s*:[^{}]*$/.test(inner)) items.push(readDeclaration(inner.replace(/;\s*$/, ''), i, next, true));
      i = next;
      continue;
    }
    const custom = /^--[-\w]*\s*:/.test(t.slice(i, i + 100));
    const at = Math.min(scanTo(t, i, end, custom ? ';}' : ';{}'), end);
    if (at < end && t[at] === '{') {
      const close = scanTo(t, at + 1, end, '}'), prelude = t.slice(i, at).trimEnd();
      items.push({ prelude, from: i, preludeTo: i + prelude.length, bodyFrom: at + 1, bodyTo: close,
                   to: Math.min(close + 1, end), items: readItems(t, at + 1, close) });
      i = close + 1;
      continue;
    }
    const text = t.slice(i, at), to = at < end && t[at] === ';' ? at + 1 : i + text.trimEnd().length;
    if (text[0] === '@') items.push({ statement: withoutComments(text).trim(), from: i, to });
    else if (text.includes(':')) items.push(readDeclaration(text, i, to, false));
    i = at + 1;
  }
  return items;
}

// A rule's runs of declarations, which the rules inside it part. The first is
// always there: it is where one is added.
function runsOf(node) {
  const isRule = (item) => item.items !== undefined;
  const first = node.items.findIndex(isRule);
  const runs = [{ from: node.bodyFrom, to: first < 0 ? node.bodyTo : node.items[first].from, decls: [] }];
  let run = runs[0];
  for (const item of node.items) {
    if (isRule(item)) run = null;
    else if (item.decl) {
      if (!run) runs.push(run = { from: item.from, to: item.to, decls: [] });
      run.decls.push(item);
      run.to = Math.max(run.to, item.to);
    }
  }
  return runs;
}

// A selector list's selectors: at the commas outside brackets and strings.
function selectorsOf(text) {
  const out = [];
  for (let from = 0; from <= text.length;) {
    const at = scanTo(text, from, text.length, ',');
    out.push(text.slice(from, at).trim());
    from = at + 1;
  }
  return out;
}

// [a, b, c] of one selector, near enough to order rules by: what is inside
// :not() and :is() counts, :where() does not.
function specificity(selector) {
  let s = selector.replace(/:where\([^()]*\)/g, ' ').replace(/"[^"]*"|'[^']*'/g, '');
  const take = (re) => { let n = 0; s = s.replace(re, () => { n++; return ' '; }); return n; };
  const attrs = take(/\[[^\]]*\]/g), ids = take(/#[-\w\\]+/g), elements = take(/::[-\w]+(\([^()]*\))?/g);
  s = s.replace(/:(not|is|has)\(/g, ' ');
  const classes = take(/\.[-\w\\]+/g) + take(/:[-\w]+/g);
  return [ids, attrs + classes, elements + take(/[a-zA-Z][-\w]*/g)];
}

// ---- style sheets ---------------------------------------------------------

const cssom = () => G.__bro_cssom;     // the page's own sheets (host_cssom_hooks.cpp)
const sheetEntries = new Map();        // the element or the sheet -> its entry
const inlineEntries = new Map();       // an element -> its style attribute's
const entryOfId = new Map();
const announced = new Set();           // ids clients were told of
let nextSheet = 1;

// A text a client reads and edits by ranges: a sheet's, or a style attribute's.
class SheetText {
  constructor(kind, owner) {
    this.id = native.compartment + '.s' + nextSheet++;
    this.kind = kind;                  // 'sheet' or 'inline'
    this.owner = owner;                // the element; null for one that has none
    this.sheet = null;
    this.origin = 'regular';
    this.text = null;
    this.given = null;                 // what a client wrote, and what the page then says
    entryOfId.set(this.id, this);
  }
  pageText() {
    if (this.kind === 'inline') return this.owner.getAttribute('style') || '';
    if (this.owner) return cssom().sheetText(this.owner);
    return Array.from(this.sheet.cssRules, (r) => r.cssText).join('\n');
  }
  // As it is now, read again when it has changed.
  now() {
    const own = this.pageText(), text = this.given && this.given.own === own ? this.given.text : own;
    if (text === this.text) return this;
    const changed = this.text !== null;
    this.text = text;
    this.starts = [0];
    for (let i = text.indexOf('\n'); i >= 0; i = text.indexOf('\n', i + 1)) this.starts.push(i + 1);
    this.items = readItems(text, 0, text.length);
    if (changed && announced.has(this.id)) send('CSS.styleSheetChanged', { styleSheetId: this.id });
    return this;
  }
  write(text) {
    if (this.kind === 'inline') this.owner.setAttribute('style', text);
    else if (this.owner) cssom().setSheetText(this.owner, text);
    else if (this.sheet.ownerRule) throw new CdpError('bro cannot change a style sheet another one imports');
    else this.sheet.replaceSync(text);
    this.given = { own: this.pageText(), text };
    this.now();
  }
  place(offset) {
    let low = 0, high = this.starts.length - 1;
    while (low < high) {
      const mid = (low + high + 1) >> 1;
      if (this.starts[mid] <= offset) low = mid; else high = mid - 1;
    }
    return [low, offset - this.starts[low]];
  }
  range(from, to) {
    const [startLine, startColumn] = this.place(from), [endLine, endColumn] = this.place(to);
    return { startLine, startColumn, endLine, endColumn };
  }
  // The offsets of a client's range.
  offsets(range) {
    const at = (line, column) => {
      if (!(line >= 0 && line < this.starts.length)) throw new CdpError('Specified range is out of bounds');
      const offset = this.starts[line] + column;
      if (!(column >= 0 && offset <= this.text.length)) throw new CdpError('Specified range is out of bounds');
      return offset;
    };
    if (!range) throw new CdpError('range is required', -32602);
    const from = at(range.startLine, range.startColumn), to = at(range.endLine, range.endColumn);
    if (to < from) throw new CdpError('Specified range is out of bounds');
    return [from, to];
  }
}

onReset.push(() => {
  sheetEntries.clear();
  inlineEntries.clear();
  entryOfId.clear();
  announced.clear();
});

function entryOf(sheet) {
  const owner = sheet.ownerNode || null, key = owner || sheet;
  let entry = sheetEntries.get(key);
  if (!entry) sheetEntries.set(key, entry = new SheetText('sheet', owner));
  entry.sheet = sheet;
  return entry.now();
}

function inlineOf(el) {
  let entry = inlineEntries.get(el);
  if (!entry) inlineEntries.set(el, entry = new SheetText('inline', el));
  return entry.now();
}

function entryById(id) {
  const entry = entryOfId.get(id);
  if (!entry) throw new CdpError('No style sheet with given id found');
  return entry.now();
}

const sheetsIn = (root) => Array.from(root.styleSheets || []).concat(Array.from(root.adoptedStyleSheets || []));

function sheetHeader(entry) {
  const sheet = entry.sheet, owner = entry.owner, [endLine, endColumn] = entry.place(entry.text.length);
  const out = { styleSheetId: entry.id, frameId: frame.frameId, sourceURL: sheet.href || '', origin: entry.origin,
                title: sheet.title || '', disabled: !!sheet.disabled, isInline: !!owner && owner.localName === 'style',
                isMutable: !owner, isConstructed: !owner, startLine: 0, startColumn: 0, length: entry.text.length,
                endLine, endColumn };
  if (owner) out.ownerNode = idOf(owner);
  return out;
}

onReplay.CSS = (session) => {
  for (const entry of sheetsIn(G.document).map(entryOf)) {
    announced.add(entry.id);
    send('CSS.styleSheetAdded', { header: sheetHeader(entry) }, session);
  }
};

// Clients are told of the document's sheets that are new, and those gone.
function syncSheets() {
  if (!config.css || !G.document) return;
  const here = new Set();
  for (const entry of sheetsIn(G.document).map(entryOf)) {
    here.add(entry.id);
    if (announced.has(entry.id)) continue;
    announced.add(entry.id);
    send('CSS.styleSheetAdded', { header: sheetHeader(entry) });
  }
  for (const id of Array.from(announced)) {
    if (here.has(id)) continue;
    announced.delete(id);
    send('CSS.styleSheetRemoved', { styleSheetId: id });
  }
}
A.syncSheets = syncSheets;
)JS";

const char* const kAgentCssRules = R"JS(
// ---- the rules that apply -------------------------------------------------

function mediaMatches(text) {
  if (!text) return true;
  try { return G.matchMedia(text).matches; } catch (e) { return false; }
}

// A nested rule's selector, on its own: what & stands for put in. In a style
// rule one without it is of what is under that rule's elements; in an @scope it
// is as it stands.
function unnested(selector, within, scoped) {
  if (within === null) return selector;
  if (scoped) selector = selector.replace(/:scope\b/g, '&');
  let out = '', found = false;
  for (let i = 0; i < selector.length;) {
    const next = Math.max(pastToken(selector, i), i + 1);
    if (selector[i] === '&') { out += within; found = true; } else out += selector.slice(i, next);
    i = next;
  }
  return found ? out : scoped ? selector : within + ' ' + selector;
}

// The style rules of the sheets in `root` (the document or a shadow root) that
// apply as the page is, but for their selectors and container queries, in
// order: { entry, node, run, shown, resolved, at }. `at` is what is around them.
function activeRules(root) {
  const out = [], keyframes = new Map();
  const layerRoot = { name: '', order: 0, sub: [] };
  let anonymous = 0;
  const layerAt = (from, path) => {
    for (const name of path ? path.split('.') : ['\0' + ++anonymous]) {
      let layer = from.sub.find((l) => l.name === name);
      if (!layer) from.sub.push(layer = { name, order: 0, sub: [] });
      from = layer;
    }
    return from;
  };
  const push = (entry, node, shown, resolved, at, all) => {
    for (const run of runsOf(node)) if (all || run.decls.length) { out.push({ entry, node, run, shown, resolved, at }); all = false; }
  };
  const walk = (entry, items, at) => {
    let imports = 0;
    for (const node of items) {
      if (node.decl) continue;
      if (node.statement !== undefined) {
        const m = /^@(layer|import)\s+([^]*)$/i.exec(node.statement);
        if (!m) continue;
        if (m[1].toLowerCase() === 'layer') {
          for (const name of m[2].split(',')) layerAt(at.layer, name.trim());
          continue;
        }
        const rule = Array.from(entry.sheet.cssRules).filter((r) => r.type === 3)[imports++], sheet = rule && rule.styleSheet;
        if (!sheet || !mediaMatches(rule.media ? rule.media.mediaText : '')) continue;
        const layer = rule.layerName === null || rule.layerName === undefined ? at.layer : layerAt(at.layer, rule.layerName);
        const imported = entryOf(sheet);
        walk(imported, imported.items, { ...at, layer });
        continue;
      }
      const prelude = withoutComments(node.prelude).trim(), rule = /^@([-\w]+)\s*([^]*)$/.exec(prelude);
      if (!rule) {
        const shown = selectorsOf(prelude), resolved = shown.map((s) => unnested(s, at.within, at.scoped));
        push(entry, node, shown, resolved, at, true);
        if (node.items.some((i) => i.items)) {
          walk(entry, node.items, { ...at, within: ':is(' + resolved.join(', ') + ')', scoped: false, nesting: [prelude].concat(at.nesting) });
        }
        continue;
      }
      const name = rule[1].toLowerCase(), text = rule[2].trim();
      const found = { text, range: null, styleSheetId: entry.id };
      const open = /^@[-\w]+\s*/.exec(node.prelude)[0].length;
      found.range = entry.range(node.from + open, node.preludeTo);
      let inside = null;
      switch (name) {
        case 'media':
          if (mediaMatches(text)) inside = { ...at, media: [{ ...found, source: 'mediaRule', sourceURL: entry.sheet.href || '' }].concat(at.media) };
          break;
        case 'supports':
          if (G.CSS.supports(text)) inside = { ...at, supports: [{ ...found, active: true }].concat(at.supports) };
          break;
        case 'container': {
          const named = /^(?!(?:not|style|scroll-state)\b)([-\w]+)\s*(?=\(|style\(|scroll-state\(|not\b)/i.exec(text);
          const container = { ...found };
          if (named) container.name = named[1];
          inside = { ...at, containers: [{ json: container, name: named ? named[1] : '', query: named ? text.slice(named[0].length) : text }].concat(at.containers) };
          break;
        }
        case 'layer':
          inside = { ...at, layer: layerAt(at.layer, text), layers: [found].concat(at.layers) };
          break;
        case 'scope': {
          const m = /^(?:\(([^]*?)\))?\s*(?:to\s*\(([^]*)\))?$/i.exec(text);
          if (m) inside = { ...at, within: m[1] ? ':where(' + m[1] + ')' : ':root', scoped: true,
                            scopes: [{ json: found, start: m[1] || ':root', end: m[2] || '' }].concat(at.scopes) };
          break;
        }
        case 'keyframes': case '-webkit-keyframes':
          keyframes.set(text.replace(/^(["'])([^]*)\1$/, '$2'), { entry, node });
          break;
      }
      if (!inside) continue;
      if (at.within !== null) push(entry, node, ['&'], [at.within], inside, false);
      walk(entry, node.items, inside);
    }
  };
  const start = { media: [], supports: [], containers: [], layer: layerRoot, layers: [], scopes: [], within: null, nesting: [] };
  for (const sheet of sheetsIn(root)) {
    const media = sheet.media ? sheet.media.mediaText : '';
    if (sheet.disabled || !mediaMatches(media)) continue;
    const entry = entryOf(sheet);
    const around = media ? { ...start, media: [{ text: media, source: entry.owner && entry.owner.localName === 'link' ? 'linkedSheet' : 'inlineSheet', styleSheetId: entry.id }] } : start;
    try { walk(entry, entry.items, around); } catch (e) { /* a sheet that cannot be read */ }
  }
  // A layer comes after those inside it, and what is in none after them all.
  let order = 0;
  const rank = (layer) => { for (const l of layer.sub) rank(l); layer.order = order++; };
  rank(layerRoot);
  out.keyframes = keyframes;
  out.layers = layerRoot;
  return out;
}

// ---- container queries ----------------------------------------------------

const cssPixels = (text, el) => {
  const m = /^(-?[\d.]+)(px|em|rem)?$/i.exec(text.trim());
  if (!m) return NaN;
  const size = (e) => parseFloat(G.getComputedStyle(e).getPropertyValue('font-size')) || 16;
  const unit = (m[2] || '').toLowerCase();
  return Number(m[1]) * (unit === 'em' ? size(el) : unit === 'rem' ? size(G.document.documentElement) : 1);
};

function contentSize(el) {
  const style = G.getComputedStyle(el), side = (name) => parseFloat(style.getPropertyValue('padding-' + name)) || 0;
  return { width: el.clientWidth - side('left') - side('right'), height: el.clientHeight - side('top') - side('bottom') };
}

// One feature of a size query; true for what is not known here, so that a rule
// is shown rather than left out.
function featureHolds(text, el) {
  const size = contentSize(el);
  const sizes = { width: size.width, 'inline-size': size.width, height: size.height, 'block-size': size.height };
  const plain = /^(?:(min|max)-)?(width|height|inline-size|block-size|orientation)\s*:\s*([^]+)$/i.exec(text);
  if (plain) {
    const name = plain[2].toLowerCase();
    if (name === 'orientation') return (size.height >= size.width ? 'portrait' : 'landscape') === plain[3].trim().toLowerCase();
    const wanted = cssPixels(plain[3], el), have = sizes[name];
    if (Number.isNaN(wanted)) return true;
    return plain[1] === undefined ? have === wanted : plain[1].toLowerCase() === 'min' ? have >= wanted : have <= wanted;
  }
  const parts = text.split(/(<=|>=|<|>|=)/);
  if (parts.length < 3) return true;
  const amount = (part) => { const name = part.trim().toLowerCase(); return name in sizes ? sizes[name] : cssPixels(part, el); };
  for (let i = 0; i + 2 < parts.length; i += 2) {
    const a = amount(parts[i]), b = amount(parts[i + 2]);
    if (Number.isNaN(a) || Number.isNaN(b)) return true;
    const holds = { '<': a < b, '>': a > b, '<=': a <= b, '>=': a >= b, '=': a === b }[parts[i + 1]];
    if (!holds) return false;
  }
  return true;
}

function queryHolds(text, el) {
  text = text.trim();
  const not = /^not\b/i.exec(text);
  if (not) return !queryHolds(text.slice(3), el);
  const words = [];                    // the bracketed parts, and what joins them
  for (let i = 0; i < text.length;) {
    if (text[i] !== '(') return true;  // style(), scroll-state()
    const end = scanTo(text, i + 1, text.length, ')');
    words.push(text.slice(i + 1, end));
    const join = /^\s*(and|or)?\s*/i.exec(text.slice(end + 1));
    if (join[1]) words.push(join[1].toLowerCase());
    i = end + 1 + join[0].length;
  }
  const one = (part) => (/^\s*(\(|not\b)/i.test(part) ? queryHolds(part, el) : featureHolds(part.trim(), el));
  let holds = words.length > 0 ? one(words[0]) : true;
  for (let i = 1; i + 1 < words.length; i += 2)
    holds = words[i] === 'or' ? one(words[i + 1]) || holds : one(words[i + 1]) && holds;
  return holds;
}

// The container that answers a query of `el`: the nearest that is one, by name.
function containerOf(el, name, needsSize) {
  for (let up = el.parentElement || (el.parentNode && el.parentNode.host); up; up = up.parentElement || (up.parentNode && up.parentNode.host)) {
    const style = G.getComputedStyle(up);
    if (name && !style.getPropertyValue('container-name').split(/\s+/).includes(name)) continue;
    if (!needsSize || /size/.test(style.getPropertyValue('container-type'))) return up;
  }
  return null;
}

const containersHold = (el, containers) => containers.every(({ name, query }) => {
  const container = containerOf(el, name, !/^\s*(style|scroll-state)\(/i.test(query));
  return container !== null && queryHolds(query, container);
});

const scopesHold = (el, scopes) => scopes.every(({ start, end }) => {
  const root = el.closest(start);
  if (!root) return false;
  const limit = end ? el.closest(end.replace(/:scope\b/g, ':is(' + start + ')')) : null;
  return !limit || !root.contains(limit) || limit === root;
});
)JS";

}  // namespace bro::cdp
