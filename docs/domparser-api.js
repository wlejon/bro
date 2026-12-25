/**
 * =============================================================================
 * DOMParser - HTML / XML Document Parser
 * =============================================================================
 *
 * Parses HTML markup string into a detached DOM Document tree with full
 * querySelector, getElementById, and node manipulation APIs.
 *
 * @example
 *   // Parse HTML markup into a new Document
 *   const parser = new DOMParser();
 *   const doc = parser.parseFromString(
 *     '<html><head><title>Parsed Doc</title></head><body><div id="app">Hello World</div></body></html>',
 *     'text/html'
 *   );
 *   console.log(doc.title);
 *   const el = doc.getElementById('app');
 *   if (el) {
 *     console.log(el.textContent);
 *   }
 *
 * @example
 *   // Parse SVG markup fragment
 *   const parser = new DOMParser();
 *   const svgDoc = parser.parseFromString('<svg><circle cx="50" cy="50" r="40"/></svg>', 'image/svg+xml');
 *   const circle = svgDoc.querySelector('circle');
 *   console.log('Parsed SVG node:', circle !== null);
 *
 * Other documents a script makes (src/bronze_host/host_document_node.cpp):
 * `document.implementation` is a DOMImplementation with
 * `createHTMLDocument(title)` (an HTMLDocument with `<!DOCTYPE html>`, a
 * `<title>` only when a title is given), `createDocument(ns, qualifiedName,
 * doctype)` (an XMLDocument, contentType by namespace: XHTML
 * application/xhtml+xml, SVG image/svg+xml, else application/xml; no root
 * element for an empty name), `createDocumentType(name, publicId, systemId)`
 * and `hasFeature()` (true). `new Document()` is an empty XML document and
 * `document.cloneNode(deep)` a copy of the page's. These documents have no
 * window: `defaultView` and `location` are null, `URL` is about:blank.
 *
 * A document is a node: `childNodes` / `firstChild` / `lastChild` are its
 * doctype and its element, `documentElement.parentNode === document`,
 * `doctype` is a DocumentType (`name`, `publicId`, `systemId`), and
 * appendChild / insertBefore / replaceChild / removeChild take one element
 * and one doctype before it (HierarchyRequestError otherwise). `importNode`
 * and `adoptNode` move nodes between documents (a document itself is
 * NotSupportedError). XMLSerializer writes namespace declarations, escapes
 * text and closes empty elements (`<rect/>`, `<br />` in XHTML), as Chromium.
 *
 * `Document.parseHTMLUnsafe(html)` is a new HTML document whose
 * `<template shadowrootmode>` elements became shadow roots; DOMParser leaves
 * them templates. `element.setHTMLUnsafe(html)` and `element.getHTML(options)`
 * are innerHTML with shadow roots (docs/custom_elements-api.js).
 *
 * XPath 1.0 (src/bronze_host/js/xpath.js), all axes and core functions:
 * `document.evaluate(expression, contextNode, resolver, type, result)`,
 * `document.createExpression(expression, resolver)` and
 * `document.createNSResolver(node)`, also on `new XPathEvaluator()`. In an HTML
 * document a name without a prefix matches HTML elements in any case; an
 * element of another namespace (an <svg>) takes a prefix the resolver knows, or
 * `*[local-name() = 'svg']`. A bad expression is a SyntaxError, an unknown
 * prefix a NamespaceError, and a variable (`$x`) a SyntaxError: none is bound.
 *
 * @example
 *   const rows = document.evaluate('//tr[td[2] > 10]', document, null,
 *                                  XPathResult.ORDERED_NODE_SNAPSHOT_TYPE);
 *   for (let i = 0; i < rows.snapshotLength; i++) rows.snapshotItem(i).classList.add('big');
 *   const total = document.evaluate('sum(//td[@class="n"])', document, null, XPathResult.NUMBER_TYPE).numberValue;
 */

// ── Classes & Interfaces ─────────────────────────────────────────────────────

/**
 * Interface for parsing XML or HTML source code from a string into a DOM Document.
 */
class DOMParser {

  /**
   * Initializes a new DOMParser instance.
   */
  constructor() {}

  /**
   * Parses a string containing either HTML or XML into a DOM Document.
   *
   * @param {string} str - Markup text to parse
   * @param {'text/html'|'text/xml'|'application/xml'|'application/xhtml+xml'|'image/svg+xml'} type - MIME type
   * @returns {Document} Parsed DOM Document instance
   */
  parseFromString(str, type) {}

}

/**
 * Serializes a DOM subtree into an XML/HTML markup string.
 */
class XMLSerializer {

  /**
   * Initializes a new XMLSerializer instance.
   */
  constructor() {}

  /**
   * Serializes the specified DOM node and its descendants to a string.
   *
   * @param {Node} node - Root node to serialize
   * @returns {string} Serialized markup string
   */
  serializeToString(node) {}

}

/**
 * Evaluates XPath 1.0 expressions; every document has the same methods.
 */
class XPathEvaluator {

  constructor() {}

  /**
   * Parses an expression to evaluate many times.
   *
   * @param {string} expression
   * @param {Object|Function|null} [resolver] - Prefix to namespace URI: a function, or an object with lookupNamespaceURI(prefix)
   * @returns {XPathExpression}
   */
  createExpression(expression, resolver) {}

  /**
   * Evaluates an expression at a node.
   *
   * @param {string} expression
   * @param {Node} contextNode
   * @param {Object|Function|null} [resolver]
   * @param {number} [type=0] - One of XPathResult's constants
   * @param {XPathResult|null} [result] - Accepted and left alone
   * @returns {XPathResult}
   */
  evaluate(expression, contextNode, resolver, type, result) {}

  /**
   * A resolver of the prefixes in scope at a node.
   *
   * @param {Node} node
   * @returns {Object}
   */
  createNSResolver(node) {}

}

/**
 * A parsed XPath expression (createExpression).
 */
class XPathExpression {

  /**
   * @param {Node} contextNode
   * @param {number} [type=0]
   * @param {XPathResult|null} [result] - Accepted and left alone
   * @returns {XPathResult}
   */
  evaluate(contextNode, type, result) {}

}

/**
 * What an XPath expression answered. A member of another result type throws a
 * TypeError.
 */
class XPathResult {

  /** @type {number} */ static ANY_TYPE = 0;
  /** @type {number} */ static NUMBER_TYPE = 1;
  /** @type {number} */ static STRING_TYPE = 2;
  /** @type {number} */ static BOOLEAN_TYPE = 3;
  /** @type {number} */ static UNORDERED_NODE_ITERATOR_TYPE = 4;
  /** @type {number} */ static ORDERED_NODE_ITERATOR_TYPE = 5;
  /** @type {number} */ static UNORDERED_NODE_SNAPSHOT_TYPE = 6;
  /** @type {number} */ static ORDERED_NODE_SNAPSHOT_TYPE = 7;
  /** @type {number} */ static ANY_UNORDERED_NODE_TYPE = 8;
  /** @type {number} */ static FIRST_ORDERED_NODE_TYPE = 9;

  /** @readonly @type {number} */ resultType;
  /** @readonly @type {number} */ numberValue;
  /** @readonly @type {string} */ stringValue;
  /** @readonly @type {boolean} */ booleanValue;
  /** @readonly @type {Node|null} */ singleNodeValue;
  /** @readonly @type {number} */ snapshotLength;
  /** @readonly @type {boolean} */ invalidIteratorState;

  /**
   * The next node of an iterator, null at the end. InvalidStateError once the
   * document has changed.
   * @returns {Node|null}
   */
  iterateNext() {}

  /**
   * @param {number} index
   * @returns {Node|null}
   */
  snapshotItem(index) {}

}


