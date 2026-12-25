/**
 * CSSOM: the page's style sheets as objects (src/bronze_host/js/cssom.js over
 * dom/document_cssom.cpp).
 *
 * - `document.styleSheets` / `shadowRoot.styleSheets`: a StyleSheetList of the
 *   sheets of the <style> and <link rel=stylesheet> elements, in tree order.
 * - `styleEl.sheet` / `linkEl.sheet`: the element's CSSStyleSheet (null when it
 *   has none), with `ownerNode`, `href` (absolute, for a <link>), `media`,
 *   `disabled`, `cssRules`, `insertRule(text, index = 0)`, `deleteRule(index)`,
 *   and the legacy `rules` / `addRule` / `removeRule`.
 * - Rules: CSSStyleRule (`selectorText`, `style`, `cssText`), CSSMediaRule
 *   (`media`, `conditionText`, `cssRules`, `insertRule`, `deleteRule`),
 *   CSSSupportsRule, CSSKeyframesRule (`name`, `cssRules`, `findRule`,
 *   `appendRule`, `deleteRule`) of CSSKeyframeRule (`keyText`, `style`),
 *   CSSFontFaceRule (`style`), CSSImportRule (`href`, `media`); @layer,
 *   @container and @scope blocks are CSSGroupingRules; any other at-rule is a
 *   CSSRule carrying its `cssText`. `CSSRule.STYLE_RULE` and the other type
 *   constants are there.
 * - A rule's `style` is a CSSStyleDeclaration: `getPropertyValue`,
 *   `getPropertyPriority`, `setProperty(name, value, 'important')`,
 *   `removeProperty`, `cssText`, `length` / `item(i)`, and camelCase or dashed
 *   property access (`rule.style.backgroundColor = 'red'`). `element.style`
 *   and `getComputedStyle(el)` are CSSStyleDeclarations too (instanceof, the
 *   toString tag, `constructor`), with the same members; the DOM's other
 *   helper objects are instances of theirs as well: `classList` / `relList`
 *   DOMTokenList (indexed, `""` a SyntaxError, a token with a space an
 *   InvalidCharacterError), `dataset` DOMStringMap, `localStorage` /
 *   `sessionStorage` Storage (members on Storage.prototype), `matchMedia()`
 *   MediaQueryList.
 * - Constructable sheets: `new CSSStyleSheet({media, disabled})`,
 *   `replaceSync(text)` and `replace(text)` (a Promise of the sheet; @import is
 *   dropped), adopted through `document.adoptedStyleSheets = [sheet]` or
 *   `shadowRoot.adoptedStyleSheets`; they cascade after that scope's own sheets.
 *
 * Every change restyles: insertRule, deleteRule, a rule's selectorText or
 * style, replaceSync, `disabled`, and adoptedStyleSheets rebuild the cascade
 * from the sheet's new text. An element's own text is left as written (as in
 * a browser), and a <style> whose sheet was edited through the CSSOM keeps the
 * edited rules if its text changes later. Removing a <style> or <link> takes
 * its rules with it; inserting one before another puts its rules before them.
 * Values serialize as written (`.a { color: red; }`), not normalised.
 *
 * Shadow trees are encapsulated: a document sheet's rules do not match inside
 * a shadow tree, and a shadow root's sheets (its <style> children, its
 * adoptedStyleSheets) match only inside it, plus `:host` / `::slotted`.
 *
 * Fonts (src/bronze_host/js/font_face.js over engine/page_fonts.cpp):
 * - A @font-face rule's font is loaded in the style pass that first sees the
 *   rule, whether the page came with it or a script added its sheet later, and
 *   text already laid out is laid out again.
 * - `new FontFace(family, source, { weight, style })`: `source` a font file's
 *   bytes (ArrayBuffer or a view; loaded at once, `status` 'loaded' or 'error')
 *   or `url(...)`, read by `load()`. `loaded` is a Promise of the face, rejected
 *   with a reason. It draws nothing until `document.fonts.add(face)`.
 * - `document.fonts`: a FontFaceSet of the rules' faces and the added ones:
 *   `add`, `has`, `delete`, `clear`, `size`, `forEach`, iteration, `status`,
 *   `ready`, `check('16px Name')` (false when a face of that family failed or is
 *   still loading; true for a name that has no face here) and
 *   `load('16px Name')`. `check` and `load` take a CSS font, size and all, and
 *   refuse anything else with a SyntaxError.
 * - `delete` of an added face returns true, and text in it is laid out again
 *   without it; a rule's face goes with its rule, and `delete` of one is false.
 *   Of two with the same family, weight and style the first is drawn: delete a
 *   face before adding the one made again.
 * - A 2D canvas draws with these fonts too.
 *
 * Custom highlights (src/bronze_host/js/dom_extras.js over
 * dom/highlight_registry.cpp and layout/highlight_paint.cpp): text painted
 * differently with no elements around it and no layout.
 * - `new Highlight(...ranges)`: a set of Ranges (followed as they and the text
 *   change) and `new StaticRange({ startContainer, startOffset, endContainer,
 *   endOffset })`s, with `add`, `delete`, `has`, `clear`, `size`, `forEach` and
 *   iteration. `priority` (a number, 0) puts one above another, the later
 *   registered winning a tie; `type` is 'highlight', 'spelling-error' or
 *   'grammar-error'.
 * - `CSS.highlights`: a map of names to Highlights (`set`, `get`, `has`,
 *   `delete`, `clear`, `size`, iteration).
 * - `::highlight(name)` styles one, and `::spelling-error` / `::grammar-error`
 *   every highlight of that type beneath it. They take color,
 *   -webkit-text-fill-color, background-color, text-decoration and text-shadow,
 *   and a parent's highlight styles reach its descendants' text.
 * - Text that ::first-letter or ::first-line styles is drawn without them.
 *
 * @example
 * // ::highlight(find) { background-color: gold; color: black; }
 * const text = document.querySelector('p').firstChild;
 * const found = new Range();
 * found.setStart(text, 4);
 * found.setEnd(text, 9);
 * CSS.highlights.set('find', new Highlight(found));
 *
 * @example
 * const sheet = document.querySelector('style').sheet;
 * sheet.insertRule('.warn { color: orange; }', sheet.cssRules.length);
 * sheet.cssRules[0].style.setProperty('margin', '0');
 *
 * const shared = new CSSStyleSheet();
 * shared.replaceSync(':host { display: block; } p { margin: 0; }');
 * element.attachShadow({ mode: 'open' }).adoptedStyleSheets = [shared];
 *
 * document.fonts.add(new FontFace('Mine', await (await fetch('assets/mine.ttf')).arrayBuffer()));
 * document.body.style.fontFamily = 'Mine';
 */
