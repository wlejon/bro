// The agent's DOM domain. A node keeps the id it was first given for as long
// as its document is shown, and nodeId and backendNodeId are the same number.

#include "cdp/agent_js.h"

namespace bro::cdp {

const char* const kAgentNodes = R"JS(
// ---- nodes ----------------------------------------------------------------

const idOfNode = new Map();
const nodeOfId = new Map();
const expanded = new Set();            // nodes whose children a client was sent
const searches = new Map();
let nextSearch = 1;

function idOf(node) {
  let id = idOfNode.get(node);
  if (id === undefined) {
    id = native.newNode();
    idOfNode.set(node, id);
    nodeOfId.set(id, node);
  }
  return id;
}

// The node a call names: by either id, or as a remote object.
function nodeOf(p) {
  if (p.objectId) {
    const v = held(p.objectId);
    if (!isNode(v)) throw new CdpError('Object id doesn\'t reference a Node');
    return v;
  }
  const id = p.nodeId || p.backendNodeId;
  if (!id) throw new CdpError('Either nodeId, backendNodeId or objectId must be specified');
  const node = nodeOfId.get(id);
  if (!node) throw new CdpError(p.nodeId ? 'Could not find node with given id' : 'No node with given id found');
  return node;
}

function elementOf(p) {
  const node = nodeOf(p);
  if (node.nodeType !== 1) throw new CdpError('Node is not an Element');
  return node;
}

// Text that is only layout is left out, as an elements panel has it.
const shownChild = (n) => n.nodeType !== 3 || /\S/.test(n.nodeValue || '');
const childrenOf = (node) => (node.childNodes ? Array.from(node.childNodes).filter(shownChild) : []);

function attributesOf(el) {
  const out = [];
  for (const name of el.getAttributeNames()) out.push(name, String(el.getAttribute(name)));
  return out;
}

// CDP's Node. `depth`: how many levels of children to include (-1: all);
// `pierce`: into shadow roots too.
function nodeJson(node, depth, pierce) {
  const id = idOf(node), type = node.nodeType;
  const out = { nodeId: id, backendNodeId: id, nodeType: type, nodeName: String(node.nodeName),
                localName: type === 1 ? String(node.localName || '') : '', nodeValue: node.nodeValue || '' };
  if (type === 1) {
    out.attributes = attributesOf(node);
    const shown = native.frameOf(node);
    if (shown) out.frameId = shown;
    if (node.shadowRoot) {
      const deep = pierce && depth !== 0 ? (depth < 0 ? -1 : depth - 1) : 0;
      out.shadowRoots = [nodeJson(node.shadowRoot, deep, pierce)];
    }
    if (node.namespaceURI === 'http://www.w3.org/2000/svg') out.isSVG = true;
  } else if (type === 9) {
    out.documentURL = String(node.URL || frame.url);
    out.baseURL = String(node.baseURI || out.documentURL);
    out.xmlVersion = '';
    out.compatibilityMode = 'NoQuirksMode';
    if (node === G.document) out.frameId = frame.frameId;
  } else if (type === 10) {
    out.nodeName = String(node.name || node.nodeName);
    out.publicId = node.publicId || '';
    out.systemId = node.systemId || '';
  } else if (type === 11 && node.host) {
    out.shadowRootType = node.mode || 'open';
  }
  if (type === 1 || type === 9 || type === 11) {
    const children = childrenOf(node);
    out.childNodeCount = children.length;
    // A lone text child comes with its element, whatever the depth.
    if (depth !== 0 || (children.length === 1 && children[0].nodeType === 3)) {
      out.children = children.map((c) => nodeJson(c, depth < 0 ? -1 : Math.max(0, depth - 1), pierce));
      expanded.add(node);
    }
  }
  return out;
}

let watched = null;                    // the document the observer is on
let observer = null;

const bringsSheet = (node) => /^(style|link)$/.test(node.localName || '');

function onMutations(records) {
  if (!config.dom) return;
  if (config.css && records.some((r) => bringsSheet(r.target) || Array.from(r.addedNodes).concat(Array.from(r.removedNodes)).some(bringsSheet)))
    syncSheets();
  for (const r of records) {
    const target = r.target, id = idOfNode.get(target);
    if (id === undefined) continue;
    if (r.type === 'attributes') {
      const value = target.getAttribute(r.attributeName);
      if (value === null) send('DOM.attributeRemoved', { nodeId: id, name: r.attributeName });
      else send('DOM.attributeModified', { nodeId: id, name: r.attributeName, value });
    } else if (r.type === 'characterData') {
      send('DOM.characterDataModified', { nodeId: id, characterData: target.nodeValue || '' });
    } else if (!expanded.has(target)) {
      send('DOM.childNodeCountUpdated', { nodeId: id, childNodeCount: childrenOf(target).length });
    } else {
      for (const node of r.removedNodes) {
        const gone = idOfNode.get(node);
        if (gone !== undefined) send('DOM.childNodeRemoved', { parentNodeId: id, nodeId: gone });
      }
      for (const node of r.addedNodes) {
        if (node.parentNode !== target || !shownChild(node)) continue;
        let before = node.previousSibling;
        while (before && !shownChild(before)) before = before.previousSibling;
        send('DOM.childNodeInserted', { parentNodeId: id, previousNodeId: before ? idOf(before) : 0,
                                        node: nodeJson(node, 0, false) });
      }
    }
  }
}

function watchDocument() {
  if (!config.dom || watched === G.document || !G.document || !G.document.documentElement) return;
  if (!observer) observer = new G.MutationObserver(onMutations);
  observer.observe(G.document, { subtree: true, childList: true, attributes: true, characterData: true });
  watched = G.document;
}

function unwatchDocument() {
  if (observer) observer.disconnect();
  watched = null;
}

onReset.push(() => {
  unwatchDocument();
  idOfNode.clear();
  nodeOfId.clear();
  expanded.clear();
  searches.clear();
});

A.nodeIdOf = (node) => idOf(node);
A.element = (text) => {
  const node = nodeOf(parse(text).params || {});
  return node.nodeType === 1 ? node : node.nodeType === 9 ? node.documentElement : node.parentElement;
};

// ---- geometry -------------------------------------------------------------

const quad = (l, t, r, b) => [l, t, r, t, r, b, l, b];

// The rects `node` is drawn in, on the page (its frame's offset added).
function rectsOf(node) {
  let from = node;
  if (node.nodeType === 3) {
    from = G.document.createRange();
    from.selectNodeContents(node);
  }
  if (typeof from.getClientRects !== 'function') return [];
  const [dx, dy] = native.frameOffset();
  return Array.from(from.getClientRects()).map((r) => ({ l: r.left + dx, t: r.top + dy, r: r.right + dx, b: r.bottom + dy }));
}

function boxModel(el) {
  if (rectsOf(el).length === 0) throw new CdpError('Could not compute box model.');
  const [dx, dy] = native.frameOffset(), r = el.getBoundingClientRect(), style = G.getComputedStyle(el);
  const side = (name) => parseFloat(style.getPropertyValue(name)) || 0;
  const edges = (prefix, suffix) => ['left', 'top', 'right', 'bottom'].map((s) => side(prefix + s + suffix));
  const inset = (box, e, sign) => [box[0] + sign * e[0], box[1] + sign * e[1], box[2] - sign * e[2], box[3] - sign * e[3]];
  const border = [r.left + dx, r.top + dy, r.right + dx, r.bottom + dy];
  const padding = inset(border, edges('border-', '-width'), 1);
  const content = inset(padding, edges('padding-', ''), 1);
  const margin = inset(border, edges('margin-', ''), -1);
  return { content: quad(...content), padding: quad(...padding), border: quad(...border), margin: quad(...margin),
           width: Math.round(r.width), height: Math.round(r.height) };
}
)JS";

const char* const kAgentDom = R"JS(
// ---- the DOM domain -------------------------------------------------------

methods['DOM.getDocument'] = (p) => {
  watchDocument();
  return { root: nodeJson(G.document, p.depth === undefined ? 2 : p.depth, !!p.pierce) };
};

methods['DOM.getFlattenedDocument'] = (p) => {
  watchDocument();
  const nodes = [];
  const flatten = (json, parent) => {
    const { children, shadowRoots, ...node } = json;
    if (parent) node.parentId = parent;
    nodes.push(node);
    for (const c of shadowRoots || []) flatten(c, json.nodeId);
    for (const c of children || []) flatten(c, json.nodeId);
  };
  flatten(nodeJson(G.document, p.depth === undefined ? -1 : p.depth, !!p.pierce), 0);
  return { nodes };
};

methods['DOM.describeNode'] = (p) => ({ node: nodeJson(nodeOf(p), p.depth === undefined ? 0 : p.depth, !!p.pierce) });

methods['DOM.requestChildNodes'] = (p, session) => {
  const node = nodeOf(p), depth = p.depth === undefined ? 1 : p.depth;
  const nodes = childrenOf(node).map((c) => nodeJson(c, depth < 0 ? -1 : depth - 1, !!p.pierce));
  expanded.add(node);
  send('DOM.setChildNodes', { parentId: idOf(node), nodes }, session);
};

methods['DOM.resolveNode'] = (p) => ({ object: remote(nodeOf(p), { group: p.objectGroup, preview: false }) });
methods['DOM.requestNode'] = (p) => ({ nodeId: idOf(nodeOf(p)) });
methods['DOM.pushNodesByBackendIdsToFrontend'] = (p) => ({ nodeIds: p.backendNodeIds.map((id) => (nodeOfId.has(id) ? id : 0)) });

methods['DOM.querySelector'] = (p) => {
  const found = nodeOf(p).querySelector(p.selector);
  return { nodeId: found ? idOf(found) : 0 };
};
methods['DOM.querySelectorAll'] = (p) => ({ nodeIds: Array.from(nodeOf(p).querySelectorAll(p.selector), idOf) });

function outerHTML(node) {
  switch (node.nodeType) {
    case 1: return node.outerHTML;
    case 3: return node.nodeValue;
    case 8: return '<!--' + node.nodeValue + '-->';
    case 9: return (node.doctype ? '<!DOCTYPE ' + node.doctype.name + '>' : '') +
                   (node.documentElement ? node.documentElement.outerHTML : '');
    case 11: return Array.from(node.childNodes).map(outerHTML).join('');
  }
  return '';
}
methods['DOM.getOuterHTML'] = (p) => ({ outerHTML: outerHTML(nodeOf(p)) });
methods['DOM.setOuterHTML'] = (p) => {
  const node = nodeOf(p);
  if (node.nodeType === 9) node.documentElement.innerHTML = p.outerHTML;
  else if (node.nodeType === 1) node.outerHTML = p.outerHTML;
  else node.nodeValue = p.outerHTML;
};

methods['DOM.getAttributes'] = (p) => ({ attributes: attributesOf(elementOf(p)) });
methods['DOM.setAttributeValue'] = (p) => { elementOf(p).setAttribute(p.name, p.value); };
methods['DOM.removeAttribute'] = (p) => { elementOf(p).removeAttribute(p.name); };
methods['DOM.setAttributesAsText'] = (p) => {
  const el = elementOf(p), holder = G.document.createElement('div');
  holder.innerHTML = '<span ' + p.text + '></span>';
  const parsed = holder.firstElementChild;
  if (!parsed) throw new CdpError('Could not parse value as attributes');
  const names = parsed.getAttributeNames();
  for (const name of names) el.setAttribute(name, parsed.getAttribute(name));
  if (p.name && !names.includes(p.name.toLowerCase())) el.removeAttribute(p.name);
};
methods['DOM.setNodeValue'] = (p) => { nodeOf(p).nodeValue = p.value; };
methods['DOM.removeNode'] = (p) => {
  const node = nodeOf(p);
  if (!node.parentNode) throw new CdpError('Cannot remove detached node');
  node.parentNode.removeChild(node);
};
methods['DOM.moveTo'] = (p) => {
  const node = nodeOf(p), target = elementOf({ nodeId: p.targetNodeId });
  target.insertBefore(node, p.insertBeforeNodeId ? nodeOf({ nodeId: p.insertBeforeNodeId }) : null);
  return { nodeId: idOf(node) };
};

methods['DOM.focus'] = (p) => {
  const el = elementOf(p);
  el.focus();
  const root = typeof el.getRootNode === 'function' ? el.getRootNode() : G.document;
  if (G.document.activeElement !== el && root.activeElement !== el) throw new CdpError('Element is not focusable');
};

methods['DOM.scrollIntoViewIfNeeded'] = (p) => {
  const node = nodeOf(p);
  if (!node.isConnected) throw new CdpError('Node is detached from document');
  if (rectsOf(node).length === 0) throw new CdpError('Node does not have a layout object');
  native.reveal(node.nodeType === 1 ? node : node.parentElement);
};
methods['DOM.getBoxModel'] = (p) => ({ model: boxModel(elementOf(p)) });
methods['DOM.getContentQuads'] = (p) => {
  const quads = rectsOf(nodeOf(p)).map((r) => quad(r.l, r.t, r.r, r.b));
  if (quads.length === 0) throw new CdpError('Could not compute content quads.');
  return { quads };
};
methods['DOM.getNodeForLocation'] = (p) => {
  const el = G.document.elementFromPoint(p.x, p.y);
  if (!el) throw new CdpError('No node found at given location');
  return { backendNodeId: idOf(el), nodeId: idOf(el), frameId: frame.frameId };
};

// A selector, or text to find in tags, attributes and text.
methods['DOM.performSearch'] = (p) => {
  const query = String(p.query), found = new Set(), low = query.toLowerCase();
  try { for (const el of G.document.querySelectorAll(query)) found.add(el); } catch (e) { /* not a selector */ }
  const visit = (node) => {
    if (node.nodeType === 1) {
      const text = '<' + node.localName + ' ' + attributesOf(node).join(' ');
      if (text.toLowerCase().includes(low)) found.add(node);
    } else if (node.nodeType === 3 || node.nodeType === 8) {
      if ((node.nodeValue || '').toLowerCase().includes(low)) found.add(node);
    }
    for (const c of node.childNodes || []) visit(c);
  };
  visit(G.document);
  const searchId = native.compartment + '.search' + nextSearch++;
  searches.set(searchId, Array.from(found));
  return { searchId, resultCount: found.size };
};
methods['DOM.getSearchResults'] = (p) => {
  const found = searches.get(p.searchId);
  if (!found) throw new CdpError('No search session with given id found');
  return { nodeIds: found.slice(p.fromIndex, p.toIndex).map(idOf) };
};
methods['DOM.discardSearchResults'] = (p) => { searches.delete(p.searchId); };

methods['DOM.setFileInputFiles'] = (p) => {
  const el = elementOf(p);
  if (el.localName !== 'input' || String(el.type).toLowerCase() !== 'file') throw new CdpError('Node is not a file input element');
  native.setFiles(el, (p.files || []).join('\n'));
};

methods['DOM.collectClassNamesFromSubtree'] = (p) => {
  const names = new Set();
  const add = (el) => { for (const c of (el.getAttribute('class') || '').split(/\s+/)) if (c) names.add(c); };
  const root = elementOf(p);
  add(root);
  for (const el of root.querySelectorAll('[class]')) add(el);
  return { classNames: Array.from(names) };
};
)JS";

}  // namespace bro::cdp
