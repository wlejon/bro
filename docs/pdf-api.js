/**
 * =============================================================================
 * bro.pdf.print, bro.pdf.pages, bro.pdf.validate - Pages and Elements to PDF
 * =============================================================================
 *
 * Prints a document, or one element of it, to a PDF: text that can be selected,
 * copied and searched, in subset embedded fonts; shapes, gradients and clips as
 * vectors; JPEG files as they are, other pictures without loss. Reading PDFs is
 * docs/pdf-read-api.js.
 *
 * The document is laid out again for paper, with `@media print` and the light
 * colour scheme, and is on the screen as before when the call returns.
 *
 * What CSS says of paper is done:
 *   - `@page { size; margin; ... }`, for all pages, `:first`, `:left`, `:right`,
 *     `:blank` and named ones (`page: chapter` on an element)
 *   - the sixteen margin boxes (`@top-left`, `@bottom-center`, ...), whose
 *     `content` has strings, `counter(page)`, `counter(pages)`, the document's own
 *     counters, `string(name)` and `element(name)`
 *   - `break-before`, `break-after`, `break-inside` and their `page-break-` names;
 *     `orphans` and `widows`
 *   - running heads: `string-set: chapter content()` on a heading, said by
 *     `string(chapter)`; or an element itself, taken out of the text by
 *     `position: running(head)` and put in a margin box by `element(head)`. Both
 *     take `first` (the default), `last`, `start` or `first-except` as a second word
 *   - footnotes: `float: footnote` puts an element at the foot of the page, with
 *     its number (`::footnote-call`, `::footnote-marker`, `counter(footnote)`)
 *     where it was. `@page { @footnote { ... } }` styles the line over them. A note
 *     there is no room for goes to the next page with the line that calls it, or
 *     with `footnote-policy: block` on the note, with that line's paragraph
 *   - figures that leave their place in the text, which goes on where they stood:
 *     `float: bottom` puts an element, caption and all, at the foot of the page it
 *     stands on, `float: top` at the top, and `float: snap-block` leaves it in place
 *     unless the page has no room for it. What has no room is at the top of the next
 *     page. None is lost, passes another one or a forced page break, or is above the
 *     first link to it (above its own place, where nothing links to it) on the same
 *     page: `float: top` is then the top of the next. Figures away from their places
 *     take up to four fifths of a page, or one alone all of it, with 12px beside
 *     each. One stays where it stands if no text would take its place, if a footnote
 *     is called in it, and in tables, flex boxes, grids, columns and boxes that clip
 *   - `bleed` and `marks: crop cross` in `@page`: what reaches over the page's edges
 *     is drawn that far, and the file says where it is to be cut (TrimBox)
 *   - `direction: rtl` or `writing-mode: vertical-rl` on `<html>`: the first page is
 *     a left one, and readers turn the pages from the right
 *   - in `::before` and `::after`: `target-counter(attr(href), page)`,
 *     `target-counters()`, `target-text()`, and `leader('.')`, which fills the line
 *   - `counter-reset: page 1` on an element, and `counter-increment: page 2` in
 *     `@page`
 *   - `bookmark-level`, `bookmark-label` and `bookmark-state: closed`; h1 to h6 are
 *     bookmarks without being told
 *
 * No line, table row or picture is cut in two, a heading stays with what follows
 * it, a table's `<thead>` and `<tfoot>` are on each page it is on, and an element
 * with `position: fixed` is on every page.
 *
 * A 2D canvas is drawn as vectors when all that was drawn on it since it was
 * last cleared is still known, else as a picture. So are WebGL, 3D scenes and
 * videos pictures. Gradients of every kind are vectors, and so are glyphs in
 * colour, but for those the system draws. What is under a filter that only
 * changes colours (`grayscale()`, `brightness()`, `opacity()`, ...) or casts a
 * shadow stays text and vectors, the shadow a picture beneath. What PDF has no
 * words for (blurs, blurred shadows, other filters, `backdrop-filter`) is a
 * picture of that part alone, at `dpi`.
 *
 * The file is tagged, for screen readers and for what takes its text out: its
 * headings, paragraphs, lists, tables, links, figures and footnotes, in the order
 * of the document whatever order they are painted in, and which way they are
 * written where that is not from the left. A picture, canvas or SVG is
 * a figure with its accessible name (`alt`, `aria-label`) as its text; one with
 * `alt=""`, `role="none"` or `aria-hidden="true"` is decoration, as are margin
 * boxes, backgrounds and repeated table heads.
 *
 * With `archive` it is written as PDF/A-2 asks, for keeping: everything it needs is
 * in it, its colours are sRGB with the profile, and it says so in XMP metadata. It
 * says it is PDF/UA-1 as well where the document has what that asks for: a title,
 * a language, text for every figure, headings that skip no level, and whole tables
 * and lists. `bro.pdf.validate` holds any PDF to both.
 *
 * With `forms`, controls are fields that can be filled in: text inputs, textareas,
 * selects, checkboxes and radio buttons, with the values they have, `required`,
 * `readonly`, `disabled` and `maxlength`. A field is called what its `name` says (its
 * `id` where it has none); a second one of the same name gets `-2`, but for the
 * radio buttons of a group, which are one field. A password's value is left out of
 * the file. Buttons, sliders, colour and file inputs, checkboxes and radio buttons with
 * `appearance: none`, and controls that are turned or partly out of sight are drawn as
 * they are. What is typed later is shown in Helvetica, Times or Courier, which the
 * file does not embed: a PDF/A file filled in by another program may no longer be one.
 *
 * Links lead out of the file or to the place in it, and headings are its
 * bookmarks. Readers number the pages as `counter(page)` does, in the style the
 * margin boxes write it in ("iv"). The same document printed twice is the same bytes: a file says when
 * it was made only when `date` is given.
 *
 * `bro-headless --pdf out.pdf <app>` prints an app's page from the command line.
 *
 * @example
 *   // The page to a file
 *   bro.pdf.print(document, { path: 'report.pdf', size: 'A4', margins: '20mm' });
 *
 * @example
 *   // One element, as bytes
 *   const bytes = bro.pdf.print(document.querySelector('#invoice'), { title: 'Invoice 114' });
 *
 * @example
 *   // Page numbers, from the page's own CSS
 *   //   @page { size: letter; margin: 1in;
 *   //           @bottom-center { content: counter(page) " / " counter(pages); } }
 *
 * @example
 *   // A table of contents with dots and page numbers
 *   //   .toc a::after { content: leader('.') target-counter(attr(href), page); }
 */

/**
 * @typedef {Object} PdfPrintOptions
 * @property {string} [path] - Write the file here (as `bro.resolveWritePath` reads it) and return its path.
 * @property {string|{width: (number|string), height: (number|string)}} [size] - Whatever `@page` says: a paper's name
 *   ('A4', 'letter landscape'), one or two CSS lengths ('6in 9in'), or numbers in CSS px. Letter where neither says.
 * @property {boolean} [landscape=false] - Turn the paper, where `@page` gives no size.
 * @property {number|string|Array<number|string>|{top?: (number|string), right?: (number|string), bottom?: (number|string), left?: (number|string)}} [margins] -
 *   Whatever `@page` says: CSS px or lengths, one to four as in CSS, or by side (0 for one left out). Half an inch where neither says.
 * @property {number} [dpi=300] - Pixels to an inch of what can only be a picture, 36 to 1200.
 * @property {boolean} [links=true] - Keep links.
 * @property {boolean} [bookmarks=true] - Make bookmarks of the headings.
 * @property {boolean} [tagged=true] - Say what the parts of the document are.
 * @property {boolean} [forms=false] - Make fields that can be filled in of the form controls.
 * @property {boolean} [archive=false] - Write PDF/A-2: level A where it is tagged, else level U.
 * @property {string} [title] - The document's title where left out.
 * @property {string} [author]
 * @property {string} [subject]
 * @property {string} [keywords]
 * @property {string} [creator] - The program the document is from.
 * @property {string} [language] - As 'en-GB'; the `lang` of `<html>` where left out.
 * @property {Date|number} [date] - When it was made, a Date or milliseconds; not said where left out.
 */

/**
 * Print to a PDF.
 *
 * @param {Document|Element} [target=document] - What to print. An element is printed alone, as wide as it is laid out on
 *   the page, made smaller when it is wider than the paper.
 * @param {PdfPrintOptions} [options]
 * @returns {Uint8Array|string} The file's bytes, or with `path` where it was written.
 * @throws {TypeError} For an option that is not what it should be, or an element that is in no document.
 */
bro.pdf.print = function(target, options) {};

/**
 * @typedef {Object} PdfRule
 * @property {string} standard - 'PDF/A-2' or 'PDF/UA-1'.
 * @property {string} clause - Of ISO 19005-2 or of ISO 14289-1, as '6.2.11.4.1'.
 * @property {string} rule - What it asks.
 */

/**
 * @typedef {Object} PdfProblem
 * @property {string} standard - 'PDF/A-2' or 'PDF/UA-1'.
 * @property {string} clause
 * @property {string} rule - What the clause asks, and the file does not do.
 * @property {string} detail - What was found, where there is more to say: a font's name, a key.
 * @property {number|null} page - The first page it is on, from 1.
 * @property {number|null} object - The number of the first object it is of.
 * @property {number} count - How often it was found.
 */

/**
 * @typedef {Object} PdfValidation
 * @property {boolean} valid - No rule checked is broken, and all of the file was read.
 * @property {boolean} complete - False when the file was too much work to read to its end.
 * @property {string[]} standards - Those it was held to.
 * @property {string[]} claims - Those its metadata says it follows.
 * @property {PdfProblem[]} problems - Each rule broken, once.
 * @property {PdfRule[]} checked - The rules it was held to.
 */

/**
 * Hold a PDF to PDF/A-2 (ISO 19005-2) and PDF/UA-1 (ISO 14289-1): the rules of both
 * that a program can decide, each with its clause. Whether a figure's text
 * describes it, or the reading order makes sense, is for a person to say.
 *
 * Not checked: the widths of glyphs in bare CFF and Type 1 programs, CIDSet and
 * CharSet, character collections other than Identity glyph by glyph, whether
 * attached files are PDF/A themselves, signatures, and objects nothing leads to.
 *
 * @param {string|Uint8Array|ArrayBuffer} source - A path or a file's bytes.
 * @param {Object} [options]
 * @param {string|string[]} [options.as] - 'PDF/A-2b', 'PDF/A-2u', 'PDF/A-2a', 'PDF/UA-1', or several. Those the file
 *   says it follows where left out, and 'PDF/A-2b' where it says none.
 * @param {string} [options.password]
 * @returns {PdfValidation}
 * @throws {Error} When the file cannot be read.
 *
 * @example
 *   const bytes = bro.pdf.print(document, { archive: true, title: 'Report' });
 *   for (const p of bro.pdf.validate(bytes, { as: ['PDF/A-2a', 'PDF/UA-1'] }).problems)
 *       console.log(`${p.standard} ${p.clause}: ${p.rule} (${p.detail}), page ${p.page}`);
 */
bro.pdf.validate = function(source, options) {};

/**
 * @typedef {Object} PdfPagesOptions
 * @property {string|{width: (number|string), height: (number|string)}} [size] - As for `bro.pdf.print`, and so are the next two.
 * @property {boolean} [landscape=false]
 * @property {number|string|Array<number|string>|{top?: (number|string), right?: (number|string), bottom?: (number|string), left?: (number|string)}} [margins]
 * @property {string} [skip] - A selector for the elements in the text that hold the pages apart on the screen. Pages are cut
 *   as if they had no height.
 * @property {string} [footnotes] - A selector for the elements in the text that call a footnote.
 * @property {function(Element): number} [footnoteHeight] - How high the note such an element calls is, in px, with the space
 *   around it. Asked for each of them at every update, before the text is laid out; needed with `footnotes`.
 */

/**
 * @typedef {Object} PdfPage
 * @property {number} number - Of all pages, from 1.
 * @property {number} counter - What `counter(page)` says on it.
 * @property {string} name - The `page` property's, or ''.
 * @property {boolean} first
 * @property {boolean} left - A left page, not a right one.
 * @property {boolean} blank - Nothing of the text is on it: a break asked for the other side.
 * @property {number} width - The paper's, in px, as all lengths here.
 * @property {number} height
 * @property {{top: number, right: number, bottom: number, left: number}} margins
 * @property {{node: Node, offset: number}|null} start - Where in the text it begins: before a character of a text node; at a
 *   picture, a control or an element with nothing in it (offset 0); or after the last child of an element that ends with an
 *   empty line. Null on a blank page, and on one of nothing but figures after the end of the text.
 * @property {number} y - Where that is below the top of the element, as the screen has it.
 * @property {number} head - How high the table heads are that are shown again at its top.
 * @property {number} foot - And the table feet shown again after its text.
 * @property {Array<{element: Element, y: number, scale: number}>} figures - The figures (`float: top`, `bottom`,
 *   `snap-block`) that are on it away from their places in the text, `y` px below its top margin. On the screen they stay
 *   where they stand in the text.
 * @property {number} above - How high the figures above its text are, with the space under them.
 * @property {number} filled - How far below its top margin the next page's text would go on, `above`, `head` and the room
 *   of figures that stand in its text on the screen included: a gap of
 *   `height + between - filled` before that text puts it at the top of the next sheet, `between` px below this one.
 * @property {number} scale - Below 1 where a picture higher than a page is made to fit this one.
 * @property {Array<{call: Element, y: number, scale: number}>} notes - The footnotes on it, `y` px below its top margin;
 *   `scale` is below 1 where they are too high together.
 * @property {number|null} notesTop - Where the space with their line begins, below its top margin.
 */

/**
 * @typedef {Object} PdfPagesChange
 * @property {number} from - The index of the first page that is another one.
 * @property {number} to - The index after the last. The pages from here on are as they were but for their numbers, and
 *   begin at the same places in the text; so are and do those before `from`.
 * @property {number} moved - How many px further down the text of those from `to` on is, gaps not counted.
 */

/**
 * The pages of an element that stays on the screen, for an editor that shows its text on
 * paper. They are cut by the rules, and the code, that `bro.pdf.print` cuts by. The
 * element is taken as it is laid out: for the same pages as in print it is as wide as a page
 * between its margins, and has the look on the screen that it has on paper.
 *
 * It opens no gaps and draws no sheets: that is for the program to do, from `page()`. A
 * gap is an element that `skip` finds, a block between two others or, within a paragraph, an
 * inline block as wide as the line with `vertical-align: top`. After a change `update()`
 * measures only the blocks right in the element that have changed.
 *
 * `@page` rules are read when this is called and when `update()` is given options. Of what
 * print does, `float: footnote`, `position: running()` and `@media print` do nothing here.
 *
 * @param {Element} element - What is on the pages.
 * @param {PdfPagesOptions} [options]
 * @returns {PdfPages}
 * @throws {TypeError} For an option that is not what it should be.
 * @throws {Error} When the element is not in a document.
 *
 * @example
 *   const pages = bro.pdf.pages(text, { size: 'A4', margins: '25mm', skip: '.gap' });
 *   for (let i = 0; i < pages.count; i++) console.log(pages.page(i).start);
 *   text.addEventListener('input', () => {
 *       const { from, to } = pages.update();
 *       for (let i = from; i < to; i++) redraw(pages.page(i));
 *   });
 */
bro.pdf.pages = function(element, options) {};

/**
 * @typedef {Object} PdfPages
 * @property {number} count - How many pages there are.
 * @property {(options?: PdfPagesOptions) => PdfPagesChange} update - Cut the text as it is now. Options, where given, take
 *   the place of all those before.
 * @property {(index: number) => PdfPage|undefined} page - A page of the last update, from 0.
 * @property {(node: Node, offset?: number) => number} pageOf - The index of the page that a place in the text is on, by the
 *   last update; -1 for a node that is not in the element. The offset counts in a text node only.
 */

/**
 * Print the page. On Windows the system's print dialog opens, and the pages chosen
 * in it go to the printer chosen in it, at up to 600 dots per inch; a page larger
 * than the paper is made to fit. On Linux and macOS, and where an agent has
 * answered with `bro-ctl pick`, the page becomes a PDF saved where the save dialog
 * says. Headless, no dialog opens: the PDF is written to the file `setPickedFiles()`
 * names, or to one named after the title.
 *
 * The window hears `beforeprint` before it is laid out and `afterprint` once its
 * pages are made; the dialog is answered later. Letter with half-inch margins,
 * unless `@page` says otherwise.
 *
 * @returns {void}
 */
window.print = function() {};
