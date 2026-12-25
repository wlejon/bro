// The agent's CSS domain: computed values, the rules an element matches with
// what is around them, and editing both live, over the sheets read by
// agent_css_sheets_js.cpp.

#include "cdp/agent_js.h"

namespace bro::cdp {

const char* const kAgentCss = R"JS(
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

// The longhands a shorthand sets, for the panel to open it up.
const longhandsOf = (name, value) =>
  (name.startsWith('--') || /\b(var|env|attr|if)\(/.test(value) ? [] : parse(native.longhands(name.toLowerCase(), value)));

function parsedOk(name, value) {
  if (name.startsWith('--') || /\b(var|env|attr|if)\(/.test(value)) return true;
  try { return G.CSS.supports(name, value); } catch (e) { return true; }
}

// A run of declarations as CDP's CSSStyle.
function styleJson(entry, run) {
  const cssProperties = run.decls.map((d) => {
    const property = { name: d.name, value: d.value + (d.important ? ' !important' : ''), implicit: false,
                       text: entry.text.slice(d.from, d.to), parsedOk: parsedOk(d.name, d.value), disabled: d.disabled,
                       range: entry.range(d.from, d.to) };
    if (d.important) property.important = true;
    if (property.parsedOk && !d.disabled) {
      const longhands = longhandsOf(d.name, d.value);
      if (longhands.length) property.longhandProperties = longhands;
    }
    return property;
  });
  return { styleSheetId: entry.id, cssProperties, shorthandEntries: [], cssText: entry.text.slice(run.from, run.to),
           range: entry.range(run.from, run.to) };
}

function inlineStyleJson(el) {
  const entry = inlineOf(el);
  return styleJson(entry, { from: 0, to: entry.text.length, decls: entry.items.filter((i) => i.decl) });
}

function selectorListJson(entry, node, shown) {
  let at = node.from;
  return { text: shown.join(', '), selectors: shown.map((text) => {
    const [a, b, c] = specificity(text), out = { text, specificity: { a, b, c } };
    const found = entry.text.indexOf(text, at);
    if (found >= 0 && found + text.length <= node.preludeTo) {
      out.range = entry.range(found, found + text.length);
      at = found + text.length;
    }
    return out;
  }) };
}

function ruleJson({ entry, node, run, shown, at }) {
  return { styleSheetId: entry.id, origin: entry.origin, style: styleJson(entry, run),
           selectorList: selectorListJson(entry, node, shown), nestingSelectors: at.nesting, media: at.media,
           supports: at.supports, containerQueries: at.containers.map((c) => c.json), layers: at.layers,
           scopes: at.scopes.map((s) => s.json) };
}

const pseudoOf = (selector) => { const m = /::([-\w]+)(\([^()]*\))?$/.exec(selector); return m ? m[1] : ''; };

const byWeight = (a, b) => {
  for (let i = 0; i < a.weight.length; i++) if (a.weight[i] !== b.weight[i]) return a.weight[i] - b.weight[i];
  return 0;
};

// The rules of `rules` that `el` matches (or its pseudo-elements, as a map of
// them), weakest first: the order CDP gives.
function matching(el, rules, pseudo) {
  const own = [], pseudos = new Map();
  rules.forEach((rule, order) => {
    const direct = [], byPseudo = new Map();
    rule.resolved.forEach((selector, i) => {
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
    if (!direct.length && !byPseudo.size) return;
    if (!containersHold(el, rule.at.containers) || !scopesHold(el, rule.at.scopes)) return;
    const add = (list, indices) => {
      const heaviest = indices.map((i) => specificity(rule.resolved[i])).sort((a, b) => b[0] - a[0] || b[1] - a[1] || b[2] - a[2])[0];
      list.push({ weight: [rule.at.layer.order, ...heaviest, order], match: { matchingSelectors: indices, rule: ruleJson(rule) } });
    };
    if (direct.length) add(own, direct);
    for (const [name, indices] of byPseudo) {
      if (!pseudos.has(name)) pseudos.set(name, []);
      add(pseudos.get(name), indices);
    }
  });
  const sorted = (list) => list.sort(byWeight).map((m) => m.match);
  return { own: sorted(own), pseudos: Array.from(pseudos, ([pseudoType, list]) => ({ pseudoType, matches: sorted(list) })) };
}

// The rules of each tree asked about, read once for a call.
function rulesByTree() {
  const read = new Map();
  return (el) => {
    const root = el.getRootNode(), tree = root.nodeType === 11 && root.host ? root : G.document;
    if (!read.has(tree)) read.set(tree, activeRules(tree));
    return read.get(tree);
  };
}

const keyTextJson = (entry, node) => ({ text: node.prelude, range: entry.range(node.from, node.preludeTo) });

function keyframesJson(name, { entry, node }) {
  const open = /^@[-\w]+\s*/.exec(node.prelude)[0].length;
  return { animationName: { text: name, range: entry.range(node.from + open, node.preludeTo) },
           keyframes: node.items.filter((i) => i.items).map((key) => ({
             styleSheetId: entry.id, origin: entry.origin, keyText: keyTextJson(entry, key),
             style: styleJson(entry, runsOf(key)[0]) })) };
}

methods['CSS.getInlineStylesForNode'] = (p) => ({ inlineStyle: inlineStyleJson(elementOf(p)) });

methods['CSS.getMatchedStylesForNode'] = (p) => {
  syncSheets();
  const el = elementOf(p), rulesOf = rulesByTree(), rules = rulesOf(el), found = matching(el, rules, true), inherited = [];
  for (let up = el; (up = up.parentElement || (up.parentNode && up.parentNode.host));)
    inherited.push({ inlineStyle: inlineStyleJson(up), matchedCSSRules: matching(up, rulesOf(up), false).own });
  const names = G.getComputedStyle(el).getPropertyValue('animation-name').split(',').map((n) => n.trim().replace(/^(["'])(.*)\1$/, '$2'));
  const cssKeyframesRules = names.filter((n) => rules.keyframes.has(n)).map((n) => keyframesJson(n, rules.keyframes.get(n)));
  return { inlineStyle: inlineStyleJson(el), matchedCSSRules: found.own, pseudoElements: found.pseudos, inherited, cssKeyframesRules };
};

methods['CSS.getLayersForNode'] = (p) => {
  const json = (layer, name) => {
    const out = { name, order: layer.order };
    if (layer.sub.length) out.subLayers = layer.sub.map((l) => json(l, l.name[0] === '\0' ? '' : l.name));
    return out;
  };
  return { rootLayer: json(rulesByTree()(elementOf(p)).layers, 'implicit outer layer') };
};
)JS";

const char* const kAgentCssEdit = R"JS(
// ---- editing them ---------------------------------------------------------

methods['CSS.getStyleSheetText'] = (p) => ({ text: entryById(p.styleSheetId).text });
methods['CSS.setStyleSheetText'] = (p) => { entryById(p.styleSheetId).write(String(p.text)); return { sourceMapURL: '' }; };

// Every rule of an entry, the outer ones first.
function* nodesOf(items) {
  for (const node of items) if (node.items) { yield node; yield* nodesOf(node.items); }
}

// Puts `text` in a range's place; what is where it began, after.
function replaceIn(id, range, text) {
  const entry = entryById(id), [from, to] = entry.offsets(range);
  entry.write(entry.text.slice(0, from) + text + entry.text.slice(to));
  return { entry, from, to: from + text.length };
}

function styleFrom(entry, from) {
  if (entry.kind === 'inline') return inlineStyleJson(entry.owner);
  for (const node of nodesOf(entry.items)) for (const run of runsOf(node)) if (run.from === from) return styleJson(entry, run);
  throw new CdpError('Source range didn\'t match existing style source range');
}

// One that does not leave a declaration block where one was changes nothing.
methods['CSS.setStyleTexts'] = (p) => {
  const before = new Map(), done = [];
  try {
    for (const edit of p.edits || []) {
      const entry = entryById(edit.styleSheetId);
      if (!before.has(entry)) before.set(entry, entry.text);
      styleFrom(entry, entry.offsets(edit.range)[0]);
      done.push(replaceIn(edit.styleSheetId, edit.range, String(edit.text)));
    }
    return { styles: done.map(({ entry, from }) => styleFrom(entry, from)) };
  } catch (e) {
    for (const [entry, text] of before) if (entry.text !== text) entry.write(text);
    throw e;
  }
};

const nodeFrom = (entry, from) => {
  for (const node of nodesOf(entry.items)) if (node.from === from) return node;
  throw new CdpError('Source range didn\'t match existing source range');
};

methods['CSS.setRuleSelector'] = (p) => {
  const entry = entryById(p.styleSheetId), node = nodeFrom(entry, entry.offsets(p.range)[0]);
  const selector = String(p.selector).trim();
  try { G.document.querySelector(selector.replace(/&/g, '*').replace(/^[>+~]/, '* $&').replace(/::[-\w]+(\([^()]*\))?/g, '')); } catch (e) {
    throw new CdpError('Selector or media text is not valid');
  }
  if (!selector || /[{}]/.test(selector)) throw new CdpError('Selector or media text is not valid');
  entry.write(entry.text.slice(0, node.from) + selector + entry.text.slice(node.preludeTo));
  const now = nodeFrom(entry, node.from);
  return { selectorList: selectorListJson(entry, now, selectorsOf(withoutComments(now.prelude).trim())) };
};

methods['CSS.setKeyframeKey'] = (p) => {
  const { entry, from } = replaceIn(p.styleSheetId, p.range, String(p.keyText).trim());
  return { keyText: keyTextJson(entry, nodeFrom(entry, from)) };
};

// The text of an at-rule's condition.
function setCondition(key, more) {
  return (p) => {
    const text = String(p.text).trim();
    if (/[{};]/.test(text)) throw new CdpError('Selector or media text is not valid');
    const { entry, from, to } = replaceIn(p.styleSheetId, p.range, text);
    return { [key]: { text, styleSheetId: entry.id, range: entry.range(from, to), ...more } };
  };
}
methods['CSS.setMediaText'] = setCondition('media', { source: 'mediaRule' });
methods['CSS.setContainerQueryText'] = setCondition('containerQuery', {});
methods['CSS.setSupportsText'] = setCondition('supports', { active: true });
methods['CSS.setScopeText'] = setCondition('scope', {});

methods['CSS.addRule'] = (p) => {
  const entry = entryById(p.styleSheetId), [at] = entry.offsets(p.location), text = String(p.ruleText);
  const read = readItems(text, 0, text.length);
  if (read.length !== 1 || !read[0].items) throw new CdpError('Rule text is not valid.');
  entry.write(entry.text.slice(0, at) + text + entry.text.slice(at));
  const node = nodeFrom(entry, at + read[0].from), shown = selectorsOf(withoutComments(node.prelude).trim());
  const around = { nesting: [], media: [], supports: [], containers: [], layers: [], scopes: [] };
  return { rule: ruleJson({ entry, node, run: runsOf(node)[0], shown, at: around }) };
};

// A client's own sheet, which the page's elements say nothing of.
methods['CSS.createStyleSheet'] = () => {
  const sheet = new G.CSSStyleSheet();
  const entry = entryOf(sheet);
  entry.origin = 'inspector';
  G.document.adoptedStyleSheets = Array.from(G.document.adoptedStyleSheets).concat([sheet]);
  syncSheets();
  return { styleSheetId: entry.id };
};

// In the rule of a sheet that gives it now, else on the element.
methods['CSS.setEffectivePropertyValueForNode'] = (p) => {
  const el = elementOf(p), name = String(p.propertyName);
  for (const { rule } of matching(el, rulesByTree()(el), false).own.reverse()) {
    const property = rule.style.cssProperties.filter((q) => q.name === name && !q.disabled).pop();
    if (!property) continue;
    replaceIn(rule.styleSheetId, property.range, name + ': ' + p.value + (property.important ? ' !important;' : ';'));
    return;
  }
  el.style.setProperty(name, p.value);
};

methods['CSS.collectClassNames'] = (p) => {
  const names = new Set();
  for (const node of nodesOf(entryById(p.styleSheetId).items))
    if (node.prelude[0] !== '@') for (const m of withoutComments(node.prelude).matchAll(/\.(-?[_a-zA-Z][-\w]*)/g)) names.add(m[1]);
  return { classNames: Array.from(names) };
};

methods['CSS.getLocationForSelector'] = (p) => {
  const entry = entryById(p.styleSheetId), ranges = [];
  for (const node of nodesOf(entry.items))
    if (withoutComments(node.prelude).trim() === p.selectorText) ranges.push(entry.range(node.from, node.preludeTo));
  if (!ranges.length) throw new CdpError('Selector could not be found in the style sheet');
  return { ranges };
};

methods['CSS.getMediaQueries'] = () => {
  const medias = [];
  for (const entry of sheetsIn(G.document).map(entryOf)) for (const node of nodesOf(entry.items)) {
    const m = /^@media\s+/i.exec(node.prelude);
    if (!m) continue;
    const text = withoutComments(node.prelude.slice(m[0].length)).trim();
    medias.push({ text, source: 'mediaRule', styleSheetId: entry.id, range: entry.range(node.from + m[0].length, node.preludeTo),
                  mediaList: text.split(',').map((one) => ({ active: mediaMatches(one.trim()), expressions: [] })) });
  }
  return { medias };
};

// ---- states ---------------------------------------------------------------

const FORCED = { hover: 1, active: 2, focus: 4, 'focus-within': 8, 'focus-visible': 16, target: 32 };
const forced = new Set();              // the elements with one

methods['CSS.forcePseudoState'] = (p) => {
  const el = elementOf(p);
  let states = 0;
  for (const name of p.forcedPseudoClasses || []) states |= FORCED[String(name).replace(/^:/, '')] || 0;
  native.force(el, states);
  if (states) forced.add(el); else forced.delete(el);
};

function releaseForced() {
  for (const el of forced) native.force(el, 0);
  forced.clear();
}
onReset.push(releaseForced);

// ---- which rules are used -------------------------------------------------

let used = null;                       // entry -> Map of a rule's start -> its end

function noteUsed() {
  const fresh = [];
  for (const { entry, node, resolved } of activeRules(G.document)) {
    let rules = used.get(entry);
    if (!rules) used.set(entry, rules = new Map());
    if (rules.has(node.from)) continue;
    const some = resolved.some((selector) => {
      // A state comes and goes, and a pseudo-element is its element's.
      const plain = selector.replace(/::[-\w]+(\([^()]*\))?/g, '').replace(/:(hover|active|focus|focus-visible|focus-within|visited)(?![-\w(])/g, '');
      try { return G.document.querySelector(/^\s*$|[\s>+~]$/.test(plain) ? plain + '*' : plain) !== null; } catch (e) { return false; }
    });
    if (!some) continue;
    rules.set(node.from, node.to);
    fresh.push({ styleSheetId: entry.id, startOffset: node.from, endOffset: node.to, used: true });
  }
  return fresh;
}

const tracking = () => { if (!used) throw new CdpError('CSS rule usage tracking is not enabled'); };
methods['CSS.startRuleUsageTracking'] = () => { used = new Map(); };
methods['CSS.takeCoverageDelta'] = () => { tracking(); return { coverage: noteUsed(), timestamp: native.now() }; };
methods['CSS.stopRuleUsageTracking'] = () => {
  tracking();
  noteUsed();
  const ruleUsage = [];
  for (const [entry, rules] of used)
    for (const [startOffset, endOffset] of rules) ruleUsage.push({ styleSheetId: entry.id, startOffset, endOffset, used: true });
  used = null;
  return { ruleUsage };
};
onReset.push(() => { if (used) used = new Map(); });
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
