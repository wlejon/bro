/**
 * CSSOM: the page's style sheets as objects (src/bronze_host/js/cssom_*.js over
 * dom/document_cssom.cpp).
 *
 * - `document.styleSheets` / `shadowRoot.styleSheets`: a StyleSheetList of the
 *   sheets of the <style> and <link rel=stylesheet> elements, in tree order.
 * - `styleEl.sheet` / `linkEl.sheet`: the element's CSSStyleSheet (null when it
 *   has none), with `ownerNode`, `href` (absolute, for a <link>), `media`,
 *   `disabled`, `cssRules`, `insertRule(text, index = 0)`, `deleteRule(index)`,
 *   and the legacy `rules` / `addRule` / `removeRule`.
 * - Rules with rules in them (`cssRules`, `insertRule`, `deleteRule`):
 *   CSSStyleRule (`selectorText`, `style`), CSSMediaRule (`media`,
 *   `conditionText`, `matches`), CSSSupportsRule (`conditionText`, `matches`),
 *   CSSContainerRule (`containerName`, `containerQuery`), CSSScopeRule
 *   (`start`, `end`), CSSLayerBlockRule (`name`), CSSStartingStyleRule,
 *   CSSPageRule (`selectorText`, `style`) of CSSMarginRule. Declarations that
 *   stand after a nested rule are a CSSNestedDeclarations (`style`).
 * - Others: CSSKeyframesRule (`name`, `cssRules`, indexes, `findRule`,
 *   `appendRule`, `deleteRule`) of CSSKeyframeRule (`keyText`, in percentages;
 *   `style`), CSSFontFaceRule (`style`), CSSImportRule (`href`, `media`,
 *   `layerName`, `supportsText`, `styleSheet`), CSSNamespaceRule (`prefix`,
 *   `namespaceURI`), CSSLayerStatementRule (`nameList`), CSSPropertyRule
 *   (`name`, `syntax`, `inherits`, `initialValue`), CSSCounterStyleRule,
 *   CSSFontPaletteValuesRule, CSSPositionTryRule, CSSViewTransitionRule, and
 *   CSSFontFeatureValuesRule with a map for each of its blocks. An @function is
 *   a CSSRule carrying its `cssText`. `CSSRule.STYLE_RULE` and the other type
 *   constants are there.
 * - A rule that is not valid is not in `cssRules`. insertRule throws a
 *   SyntaxError for one, an IndexSizeError for an index past the end, and a
 *   HierarchyRequestError where that rule may not stand (an @import after a
 *   style rule, any @import in an @media).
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
 * a browser). When that text changes the element has a new sheet of it, without
 * the edits; the old sheet object belongs to nothing (`ownerNode` null).
 * Removing a <style> or <link> takes its rules with it; inserting one before
 * another puts its rules before them. A sheet's text is written back in one
 * shape (`.a { color: red; }`): selectors and values in the CSSOM's form,
 * declarations that no property takes left out.
 *
 * Custom properties: `CSS.registerProperty({ name, syntax = '*', inherits,
 * initialValue })` does for the running document what an @property rule does in
 * a sheet. A registered property computes to its initial value where nothing
 * valid is set, and transitions and animations blend it by its syntax, with
 * everything that reads it through var() following. A TypeError without a name
 * or `inherits`, an InvalidModificationError for a name registered already, a
 * SyntaxError for a bad name, syntax or initial value.
 *
 * `getComputedStyle(el, pseudo)` is a new, live, read-only declaration at each
 * call (writing throws a NoModificationAllowedError) that lists every longhand
 * and the element's custom properties. Lengths are in px, and `top`, `right`,
 * `bottom` and `left` of a positioned box are the used ones. An element with no
 * box answers its computed values, one in no document `""`. `pseudo` is any
 * pseudo-element ("::before", "::highlight(name)"); text after a colon that is
 * not one gives a declaration of length 0, text without a colon the element's.
 *
 * Sizes and zoom: under `zoom`, `getBoundingClientRect()` is in page pixels,
 * while `getComputedStyle()`, `offset*`, `client*` and `scroll*` are in the
 * element's own; `element.currentCSSZoom` is the factor between them.
 * `field-sizing: content` makes an input, textarea or select as large as what
 * is in it. `calc-size(auto, size / 2)` computes with a content size, and
 * `interpolate-size: allow-keywords` lets width and height transition to and
 * from `auto`, `min-content`, `max-content` and `fit-content`.
 *
 * 3D transforms: `transform-style: preserve-3d` keeps an element's children in
 * depth with it and with each other, through any run of such elements. Each is
 * a plane placed by all of their transforms and perspectives; the nearest is
 * painted last and is the one `elementFromPoint` and the pointer find, planes
 * that pass through one another are cut where they meet, and z-index and tree
 * order decide only within one plane. The element is flat all the same when it
 * has an opacity below 1, an overflow other than visible (`clip` too), a
 * filter, backdrop-filter, clip-path, mask, mix-blend-mode, `isolation:
 * isolate`, paint containment or a content-visibility. `backface-visibility:
 * hidden` leaves out a box turned away, by the transforms of its 3D rendering
 * context, though not the planes in one that keeps depth. A `::before` or
 * `::after` with a transform or a hidden back is a plane as a child is, though
 * what is hit there is found by the element's own planes. A canvas or a 3D
 * scene composites over its bounding rectangle, not turned.
 *
 * `details::details-content` styles the box round what a <details> shows besides
 * its summary: a block, `content-visibility: hidden` while closed. With
 * `height: 0` closed and `auto` open it opens and closes smoothly under
 * `transition: height .2s, content-visibility .2s allow-discrete` and
 * `interpolate-size: allow-keywords`. Its transition events reach no listener.
 *
 * `scroller::scroll-button(down)` (up, left, right, prev, next and the logical
 * sides too) with a `content` is a button beside the scroller that scrolls it by
 * most of a page and is `:disabled` where there is no further.
 * `scroll-marker-group: before | after` on a scroller makes a
 * `::scroll-marker-group` box beside it, with an `item::scroll-marker` for each
 * element inside that gives one `content`: a click scrolls to the item, and the
 * marker of the item scrolled to is `:target-current` (those round it
 * `:target-before` and `:target-after`); the arrow keys go from one marker to
 * the next. In an element with
 * `scroll-target-group: auto` the links to `#ids` match those too. Events on a
 * marker are the item's, on a button the scroller's. The page's own scroller has
 * no such boxes, their `content` takes strings, attr() and counters (a marker's
 * from its scroller down), and they have no transitions.
 *
 * Leaving the top layer: with `transition: opacity .2s, display .2s
 * allow-discrete, overlay .2s allow-discrete` a dialog or popover stays shown,
 * above the page, until its closing transition is over. `@starting-style` gives
 * what it opens from.
 *
 * Shadow trees are encapsulated: a document sheet's rules do not match inside
 * a shadow tree, and a shadow root's sheets (its <style> children, its
 * adoptedStyleSheets) match only inside it, plus `:host` / `::slotted`.
 *
 * Fonts (src/bronze_host/js/font_face.js over engine/page_fonts.cpp):
 * - A @font-face rule's font is loaded in the style pass that first sees the
 *   rule, whether the page came with it or a script added its sheet later, and
 *   text already laid out is laid out again.
 * - A font file is TrueType, OpenType, WOFF or WOFF2 (of a WOFF2 collection, the
 *   first font). `src` names files, http(s) URLs (kept in the remote cache),
 *   `data:` and `blob:` URLs, and the first that can be read is the face;
 *   `local()` is skipped, and so is what `format()` or `tech()` says is of a
 *   kind there is no reader for (`embedded-opentype`, `svg`, `color-svg`,
 *   `features-graphite`, `incremental-*`).
 * - A rule's `font-weight` and `font-stretch` may be ranges (`100 900`, `75%
 *   125%`), which a variable font's weight and width follow. Text sets the other
 *   axes with `font-variation-settings: "GRAD" 80`; an `opsz` axis of a page's
 *   font follows the font size unless `font-optical-sizing: none`. Of a
 *   family's faces the nearest in width comes first, then style, then weight.
 *   `unicode-range` says which characters it is for; `size-adjust`,
 *   `ascent-override`, `descent-override` and `line-gap-override` change its size
 *   and line; `font-feature-settings` and `font-variation-settings` are what its
 *   text has unless it says otherwise. `font-display` is kept and changes
 *   nothing, as a font is there before the text is drawn.
 * - A character the first family lacks is looked for in the ones named after it,
 *   then in the system's fonts.
 * - `font-variant` with its longhands (`-ligatures`, `-caps`, `-numeric`,
 *   `-east-asian`, `-position`, `-alternates`) selects the font's own forms; the
 *   names in `font-variant-alternates: styleset(nice)` are those an
 *   `@font-feature-values` rule gives the family. Small capitals a font has none
 *   of are its capitals at 0.7 of the size. `font-synthesis` (`-weight`,
 *   `-style`, `-small-caps`) turns off made bold, slant and small capitals.
 * - `font-size-adjust: 0.5` (or `cap-height 0.7`, `ch-width`, `ic-width`,
 *   `ic-height`, `from-font`) sizes each font so that its x-height is that much
 *   of the font size, those a missing character is found in too.
 * - `font-palette` (`light`, `dark`, or the `--name` of an
 *   `@font-palette-values` rule for the family) picks the colours of a COLR
 *   font. There is no `palette-mix()`.
 * - `new FontFace(family, source, descriptors)`: `source` a font file's
 *   bytes (ArrayBuffer or a view; loaded at once, `status` 'loaded' or 'error')
 *   or `url(...)`, read by `load()`. `loaded` is a Promise of the face, rejected
 *   with a reason. It draws nothing until `document.fonts.add(face)`.
 *   Descriptors, which are properties too: `style`, `weight`, `stretch`,
 *   `unicodeRange`, `featureSettings`, `variationSettings`, `display`,
 *   `ascentOverride`, `descentOverride`, `lineGapOverride`, `sizeAdjust`. A value
 *   one cannot have is a SyntaxError. Setting one of an added face lays its text
 *   out again; a rule's face refuses with an InvalidModificationError.
 * - `document.fonts`: a FontFaceSet of the rules' faces and the added ones:
 *   `add`, `has`, `delete`, `clear`, `size`, `forEach`, iteration, `status`,
 *   `ready`, `check('16px Name')` (false when a face of that family failed or is
 *   still loading; true for a name that has no face here) and
 *   `load('16px Name')`. `check` and `load` take a CSS font, size and all, and
 *   refuse anything else with a SyntaxError.
 * - `delete` of an added face returns true, and text in it is laid out again
 *   without it; a rule's face goes with its rule, and `delete` of one is false.
 *   Of two with the same family, weight and style a character is drawn with the
 *   later one that has it.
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
