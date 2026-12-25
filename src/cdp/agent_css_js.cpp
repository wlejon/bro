// The agent's CSS domain (what an elements panel reads: computed values, the
// rules an element matches, its inline style) and its Accessibility domain.

#include "cdp/agent_js.h"

namespace bro::cdp {

const char* const kAgentCss = R"JS(
// ---- style sheets ---------------------------------------------------------

const sheetIds = new Map();
const sheetOfId = new Map();
let nextSheet = 1;

function sheetId(sheet) {
  let id = sheetIds.get(sheet);
  if (id === undefined) {
    id = native.compartment + '.s' + nextSheet++;
    sheetIds.set(sheet, id);
    sheetOfId.set(id, sheet);
  }
  return id;
}

onReset.push(() => { sheetIds.clear(); sheetOfId.clear(); });

const sheetsOf = () => Array.from(G.document.styleSheets).concat(Array.from(G.document.adoptedStyleSheets || []));

function sheetText(sheet) {
  const owner = sheet.ownerNode;
  if (owner && owner.localName === 'style') return owner.textContent || '';
  return Array.from(sheet.cssRules, (r) => r.cssText).join('\n');
}

function sheetHeader(sheet) {
  const owner = sheet.ownerNode, text = sheetText(sheet), lines = text.split('\n');
  const out = { styleSheetId: sheetId(sheet), frameId: frame.frameId, sourceURL: sheet.href || '', origin: 'regular',
                title: sheet.title || '', disabled: !!sheet.disabled, isInline: !!owner && owner.localName === 'style',
                isMutable: false, isConstructed: !owner, startLine: 0, startColumn: 0, length: text.length,
                endLine: lines.length - 1, endColumn: lines[lines.length - 1].length };
  if (owner) out.ownerNode = idOf(owner);
  return out;
}

onReplay.CSS = (session) => {
  for (const sheet of sheetsOf()) send('CSS.styleSheetAdded', { header: sheetHeader(sheet) }, session);
};

methods['CSS.getStyleSheetText'] = (p) => {
  const sheet = sheetOfId.get(p.styleSheetId);
  if (!sheet) throw new CdpError('No style sheet with given id found');
  return { text: sheetText(sheet) };
};

// ---- styles ---------------------------------------------------------------

let propertyNames = null;

methods['CSS.getComputedStyleForNode'] = (p) => {
  const style = G.getComputedStyle(elementOf(p)), computedStyle = [];
  if (!propertyNames) propertyNames = parse(native.cssNames());
  for (const name of propertyNames) {
    const value = style.getPropertyValue(name);
    if (value !== '') computedStyle.push({ name, value });
  }
  return { computedStyle };
};

function styleJson(style, sheet) {
  const cssProperties = [];
  for (let i = 0; i < style.length; i++) {
    const name = style.item(i), value = style.getPropertyValue(name), important = style.getPropertyPriority(name) === 'important';
    cssProperties.push({ name, value, important, implicit: false, disabled: false,
                         text: name + ': ' + value + (important ? ' !important' : '') + ';' });
  }
  const out = { cssProperties, shorthandEntries: [], cssText: style.cssText };
  if (sheet) out.styleSheetId = sheetId(sheet);
  return out;
}

// A selector list's selectors: at the commas outside brackets and strings.
function selectorsOf(text) {
  const out = [];
  let depth = 0, quote = '', from = 0;
  for (let i = 0; i < text.length; i++) {
    const c = text[i];
    if (c === '\\') i++;
    else if (quote) { if (c === quote) quote = ''; }
    else if (c === '"' || c === "'") quote = c;
    else if (c === '(' || c === '[') depth++;
    else if (c === ')' || c === ']') depth--;
    else if (c === ',' && depth === 0) { out.push(text.slice(from, i).trim()); from = i + 1; }
  }
  out.push(text.slice(from).trim());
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

const pseudoOf = (selector) => { const m = /::([-\w]+)(\([^()]*\))?$/.exec(selector); return m ? m[1] : ''; };

function mediaMatches(text) {
  if (!text) return true;
  try { return G.matchMedia(text).matches; } catch (e) { return false; }
}

// Every style rule that applies as the page is, in order, with the media
// queries around it.
function activeRules() {
  const out = [];
  const walk = (rules, sheet, media) => {
    for (const rule of rules) {
      if (rule.type === 1) {
        out.push({ rule, sheet, media });
      } else if (rule.type === 4) {
        const text = rule.media.mediaText;
        if (mediaMatches(text)) walk(rule.cssRules, sheet, [{ text, source: 'mediaRule' }].concat(media));
      } else if (rule.type === 12) {
        if (G.CSS && G.CSS.supports(rule.conditionText)) walk(rule.cssRules, sheet, media);
      } else if (rule.type === 0 && rule.cssRules && /^@layer\b/.test(rule.cssText)) {
        walk(rule.cssRules, sheet, media);
      }
    }
  };
  for (const sheet of sheetsOf()) {
    if (sheet.disabled || !mediaMatches(sheet.media ? sheet.media.mediaText : '')) continue;
    try { walk(sheet.cssRules, sheet, []); } catch (e) { /* a sheet that cannot be read */ }
  }
  return out;
}

// The rules of `rules` that `el` matches (or its pseudo-elements, as a map of
// them), weakest first: the order CDP gives.
function matching(el, rules, pseudo) {
  const own = [], pseudos = new Map();
  rules.forEach(({ rule, sheet, media }, order) => {
    const selectors = selectorsOf(rule.selectorText);
    const add = (list, indices) => {
      const weight = indices.map((i) => specificity(selectors[i])).sort((a, b) => b[0] - a[0] || b[1] - a[1] || b[2] - a[2])[0];
      list.push({ weight, order, match: {
        matchingSelectors: indices,
        rule: { styleSheetId: sheetId(sheet), origin: 'regular', media, style: styleJson(rule.style, sheet),
                selectorList: { text: rule.selectorText, selectors: selectors.map((text) => ({ text })) } } } });
    };
    const direct = [], byPseudo = new Map();
    selectors.forEach((selector, i) => {
      const name = pseudoOf(selector);
      if (name && !pseudo) return;
      const base = name ? selector.slice(0, selector.lastIndexOf('::')) || '*' : selector;
      let matches = false;
      try { matches = el.matches(/[\s>+~]$/.test(base) ? base + '*' : base); } catch (e) { return; }
      if (!matches) return;
      if (!name) direct.push(i);
      else if (byPseudo.has(name)) byPseudo.get(name).push(i);
      else byPseudo.set(name, [i]);
    });
    if (direct.length) add(own, direct);
    for (const [name, indices] of byPseudo) {
      if (!pseudos.has(name)) pseudos.set(name, []);
      add(pseudos.get(name), indices);
    }
  });
  const sorted = (list) => list.sort((a, b) => a.weight[0] - b.weight[0] || a.weight[1] - b.weight[1] ||
                                               a.weight[2] - b.weight[2] || a.order - b.order).map((m) => m.match);
  return { own: sorted(own), pseudos: Array.from(pseudos, ([pseudoType, list]) => ({ pseudoType, matches: sorted(list) })) };
}

methods['CSS.getInlineStylesForNode'] = (p) => ({ inlineStyle: styleJson(elementOf(p).style, null) });

methods['CSS.getMatchedStylesForNode'] = (p) => {
  const el = elementOf(p), rules = activeRules(), found = matching(el, rules, true), inherited = [];
  for (let up = el.parentElement; up; up = up.parentElement)
    inherited.push({ inlineStyle: styleJson(up.style, null), matchedCSSRules: matching(up, rules, false).own });
  return { inlineStyle: styleJson(el.style, null), matchedCSSRules: found.own, pseudoElements: found.pseudos, inherited,
           cssKeyframesRules: [] };
};
)JS";

const char* const kAgentAccessibility = R"JS(
// ---- the accessibility tree -----------------------------------------------

// The engine's roles, as Chrome names them.
const axRoles = {
  unknown: 'generic', window: 'generic', radio_button: 'radio', text_input: 'textbox', terminal: 'textbox',
  label: 'LabelText', list_item: 'listitem', menu_item: 'menuitem', menu_bar: 'menubar', progress_bar: 'progressbar',
  scroll_bar: 'scrollbar', tree_item: 'treeitem', table_cell: 'cell', table_row: 'row', table_column: 'columnheader',
  group: 'group', panel: 'generic', tab_list: 'tablist', tab_panel: 'tabpanel', spin_button: 'spinbutton',
  status_bar: 'status', section: 'generic', canvas: 'Canvas', scroll_pane: 'generic' };

const axValue = (type, value) => ({ type, value });

function axNode(node, childIds, parentId) {
  const id = String(idOf(node));
  const out = { nodeId: id, ignored: false, backendDOMNodeId: idOf(node), childIds, properties: [] };
  if (parentId) out.parentId = parentId;
  const property = (name, type, value) => out.properties.push({ name, value: axValue(type, value) });
  if (node.nodeType === 9) {
    out.role = axValue('internalRole', 'RootWebArea');
    out.name = axValue('computedString', node.title || '');
    out.frameId = frame.frameId;
    property('focusable', 'booleanOrUndefined', true);
    property('url', 'string', frame.url);
    return out;
  }
  if (node.nodeType === 3) {
    out.role = axValue('internalRole', 'StaticText');
    out.name = axValue('computedString', (node.nodeValue || '').replace(/\s+/g, ' ').trim());
    return out;
  }
  const text = native.ax(node), ax = text ? parse(text) : null;
  if (!ax || /^(none|presentation)$/.test(node.getAttribute('role') || '')) {
    out.ignored = true;
    out.role = axValue('role', 'none');
    return out;
  }
  const authored = (node.getAttribute('role') || '').trim().split(/\s+/)[0];
  const role = authored || axRoles[ax.role] || ax.role;
  out.role = axValue('role', role);
  out.name = axValue('computedString', ax.name);
  if (ax.description) out.description = axValue('computedString', ax.description);
  if (ax.range) {
    out.value = axValue('number', ax.range.now);
    property('valuemin', 'number', ax.range.min);
    property('valuemax', 'number', ax.range.max);
  } else if (typeof node.value === 'string' && /^(input|textarea|select)$/.test(node.localName) &&
             role !== 'checkbox' && role !== 'radio' && role !== 'button') {
    if (node.value) out.value = axValue('string', node.type === 'password' ? '\u2022'.repeat(node.value.length) : node.value);
  }
  const has = new Set(ax.states);
  if (has.has('disabled')) property('disabled', 'boolean', true);
  if (has.has('invalid')) property('invalid', 'token', 'true');
  if (has.has('focusable')) property('focusable', 'booleanOrUndefined', true);
  if (has.has('focused')) property('focused', 'booleanOrUndefined', true);
  if (has.has('editable')) property('editable', 'token', 'plaintext');
  for (const name of ['multiline', 'multiselectable', 'readonly', 'required', 'modal', 'selected'])
    if (has.has(name)) property(name, 'boolean', true);
  if (has.has('hasPopup')) property('hasPopup', 'token', node.getAttribute('aria-haspopup') || 'menu');
  if (has.has('expanded') || has.has('collapsed')) property('expanded', 'booleanOrUndefined', has.has('expanded'));
  if (role === 'checkbox' || role === 'radio' || role === 'switch' || role === 'menuitemcheckbox')
    property('checked', 'tristate', has.has('mixed') ? 'mixed' : String(has.has('checked')));
  if (role === 'heading') {
    const level = Number(node.getAttribute('aria-level')) || Number((/^h([1-6])$/.exec(node.localName) || [])[1]) || 2;
    property('level', 'integer', level);
  }
  return out;
}

const NOT_SPOKEN = /^(script|style|template|head|meta|link|title|noscript)$/;

function axHidden(node) {
  if (node.nodeType === 3) return !/\S/.test(node.nodeValue || '');
  if (node.nodeType !== 1) return true;
  if (NOT_SPOKEN.test(node.localName) || node.getAttribute('aria-hidden') === 'true') return true;
  const style = G.getComputedStyle(node);
  return style.getPropertyValue('display') === 'none' || style.getPropertyValue('visibility') === 'hidden';
}

// The nodes under `root`, itself first; `depth` levels of them.
function axTree(root, depth, parentId) {
  native.axSync();
  const out = [];
  const visit = (node, left, parent) => {
    const from = node.shadowRoot || node;
    const children = childrenOf(from).filter((c) => !axHidden(c));
    const json = axNode(node, children.map((c) => String(idOf(c))), parent);
    out.push(json);
    if (left !== 0) for (const c of children) visit(c, left - 1, json.nodeId);
  };
  visit(root, depth, parentId);
  return out;
}

methods['Accessibility.getFullAXTree'] = (p) => ({ nodes: axTree(G.document, p.depth === undefined ? -1 : p.depth, '') });
methods['Accessibility.getRootAXNode'] = () => ({ node: axTree(G.document, 0, '')[0] });
methods['Accessibility.getChildAXNodes'] = (p) => {
  const node = nodeOfId.get(Number(p.id));
  if (!node) throw new CdpError('Invalid ID');
  return { nodes: axTree(node, 1, '').slice(1) };
};

function axAncestors(node) {
  const out = [];
  for (let up = node.parentNode; up; up = up.parentNode || up.host) if (up.nodeType !== 11) out.push(axTree(up, 0, '')[0]);
  return out;
}
methods['Accessibility.getPartialAXTree'] = (p) => {
  const node = nodeOf(p), own = axTree(node, 0, '');
  return { nodes: p.fetchRelatives === false ? own : own.concat(axAncestors(node)) };
};
methods['Accessibility.getAXNodeAndAncestors'] = (p) => {
  const node = nodeOf(p);
  return { nodes: axTree(node, 0, '').concat(axAncestors(node)) };
};
methods['Accessibility.queryAXTree'] = (p) => ({
  nodes: axTree(nodeOf(p), -1, '').filter((n) => !n.ignored &&
    (p.accessibleName === undefined || n.name.value === p.accessibleName) &&
    (p.role === undefined || n.role.value === p.role)) });
)JS";

}  // namespace bro::cdp
