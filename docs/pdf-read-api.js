/**
 * =============================================================================
 * bro.pdf.open - Reading and changing PDFs
 * =============================================================================
 *
 * What a PDF says (its text in reading order, words with their places, tables as
 * rows of cells, all of it as a tree of sections or as Markdown, with its
 * figures as pictures), how it differs from another version, what it is
 * (information, outline, links, form fields, signatures) and how it looks (its
 * pages drawn to a canvas or to pixels). And what is there changed: forms
 * filled in, annotations written, text and pictures taken out for good, pages
 * put in another order, turned, cut and joined with those of other files.
 *
 * A change is seen at once by everything that is asked of the document
 * afterwards; `pdf.save()` writes it to a file. What cannot be done throws, and
 * then nothing was changed.
 *
 * Pages are numbered from 1. Places are in points (1/72 inch) from the top left
 * of the page as it is read, y down, whatever its rotation.
 *
 * A damaged file is read as far as it goes, and `problems` says what was wrong
 * with it. No file can use more than bounded memory and about thirty seconds a
 * call; what that leaves out is in `problems` too.
 *
 * A page that is a scan has no text of its own: `page.text()` is empty and
 * `page.pictures()` has one the size of the page. Some scans carry text drawn
 * invisibly behind the picture, which is read like any other (`word.hidden`).
 * `page.read()` reads the letters off the picture itself (see bro.ocr for what
 * that can and cannot do), and so does `pdf.read({ scan: true })`.
 *
 * Not read: the older Asian character maps by name (GBK-EUC-H, 90ms-RKSJ-H,
 * ...); the Identity and Unicode ones are.
 *
 * Colours come out as sRGB: through their ICC profiles (by matrix or by tables,
 * of up to 15 inks) with the rendering intent the page names, black staying
 * black. Plain CMYK is taken for that of the press the document is made for,
 * where it names one.
 *
 * An `<iframe>`, `<embed>` or `<object data>` whose source is a .pdf shows it
 * in a viewer that scrolls and whose text can be selected and copied
 * (`bro.pdf.view`); `#page=3` at the end of the source opens it there.
 *
 * @example
 *   const pdf = bro.pdf.open('reports/2024.pdf');
 *   console.log(pdf.pageCount, pdf.info.Title);
 *   console.log(pdf.page(3).text());
 *   for (const table of pdf.page(3).tables())
 *     for (const row of table.rows) console.log(row.join(' | '));
 *   for (const hit of pdf.search('net income')) console.log(hit.page, hit.context);
 *   pdf.page(1).render(document.querySelector('canvas'), { width: 1200 });
 *
 * @example
 *   const form = bro.pdf.open('application.pdf');
 *   form.fill({ name: 'Ada Lovelace', member: true, country: 'Portugal' });
 *   form.page(1).annotate({ type: 'highlight', boxes: form.search('deadline')[0].boxes, text: 'Friday!' });
 *   form.append(bro.pdf.open('letter.pdf'), { pages: [1, 2] });
 *   form.save({ path: 'application-filled.pdf' });
 *
 * @example
 *   const report = bro.pdf.open('report.pdf');
 *   for (const hit of report.search('Jane Doe')) report.page(hit.page).redact(hit.boxes);
 *   report.save({ path: 'report-public.pdf' });
 */

/**
 * Opens a PDF.
 *
 * Throws an Error whose `code` is 'password' when it is encrypted and the
 * password (or the lack of one) is wrong, and 'unreadable' when nothing can be
 * made of the file.
 *
 * @param {string|ArrayBuffer|ArrayBufferView} source  A path, or the file's
 *   bytes (copied). Of a large file only the parts that are asked for are read.
 * @param {Object} [options]
 * @param {string} [options.password]  The user's or the owner's.
 * @returns {PdfDocument}
 */
bro.pdf.open = function (source, options) {};

/**
 * A new document without a page, to `addPage` to and to `append` others to.
 * @returns {PdfDocument}
 */
bro.pdf.create = function () {};

/**
 * A certificate to sign with, for who has none: a new key and a certificate
 * signed by itself, as a PKCS #12 file. Others see that signatures made with it
 * are by one hand, but have only its word for whose.
 * @param {Object} options
 * @param {string} options.name
 * @param {string} [options.organization]
 * @param {string} [options.email]
 * @param {string} options.password  Seals the file.
 * @param {number} [options.days=1825]  How long it is valid.
 * @returns {Uint8Array}
 */
bro.pdf.createIdentity = function (options) {};

/**
 * Shows a PDF in an element, which it fills: pages one under another, drawn as
 * they come into sight, with links that lead within the document, and text that
 * is selected by dragging and copied with Ctrl+C.
 *
 * @param {HTMLElement} element  One of a definite height.
 * @param {PdfDocument|string|ArrayBuffer|ArrayBufferView} source
 * @param {Object} [options]
 * @param {string} [options.password]
 * @param {number} [options.page=1]  Shown first.
 * @param {number} [options.scale]  CSS pixels to a point; left out, the pages fit the element's width.
 * @param {string} [options.background='#525659']  Around the pages.
 * @param {function(string): void} [options.onLink]  Called with the address of a link that leads out of the document.
 * @param {function(number, HTMLElement, number): void} [options.onShow]  Called
 *   with a page's number, its element and the scale when it comes into sight, and
 *   again after another scale or `update()`: for an app to put its own elements
 *   over the page. The first calls come before `view` returns.
 * @param {function(Array, boolean): void} [options.onFind]  Called as a search
 *   goes on, with `found` as it is by then and whether that is all.
 * @returns {PdfView}
 */
bro.pdf.view = function (element, source, options) {};

/**
 * @typedef {Object} PdfBox
 * @property {number} x
 * @property {number} y
 * @property {number} width
 * @property {number} height
 */

/**
 * What is written on a page rather than in it. `annotate` takes these with
 * `type` and what the type needs; `annotations` gives them, with `id`.
 *
 * - 'highlight', 'underline', 'strikeout', 'squiggly': `boxes`, of the text
 *   (those of a search hit, or of words)
 * - 'note': `x` and `y` of an icon, and its `text`
 * - 'text': `text` in a box; without `width` and `height` as large as it needs,
 *   with only `width` as high as its lines are then. The box of one whose text
 *   or `size` is changed grows with it.
 *   `size`, `font`, `bold`, `color` of the letters, `fill` behind them
 * - 'ink': `strokes`, each a list of [x, y]
 * - 'line' (two), 'polyline', 'polygon': `points`, a list of [x, y]
 * - 'rectangle', 'ellipse': the box, `color` of its line and `fill`
 * - 'stamp': the box, and `text` or an `image`
 * - 'link': the box, and `url` or `page`
 *
 * One that was read can be of another of PDF's types, named in lower case
 * ('caret', 'fileattachment').
 * @typedef {Object} PdfAnnotation
 * @property {string} type
 * @property {number} [id]  With one, `annotate` changes that annotation; what is left out stays.
 * @property {number} [x]
 * @property {number} [y]
 * @property {number} [width]
 * @property {number} [height]
 * @property {PdfBox[]} [boxes]
 * @property {number[][][]} [strokes]
 * @property {number[][]} [points]
 * @property {string} [text]  What it says: shown in a 'text' or a 'stamp', beside the page for the others.
 * @property {string} [author]
 * @property {string} [subject]
 * @property {string} [created]  ISO 8601, when it was read.
 * @property {string} [modified]
 * @property {string|null} [color]  '#rrggbb'
 * @property {string|null} [fill]
 * @property {number} [opacity=1]
 * @property {number} [lineWidth]  In points; 0 for none.
 * @property {number} [size=12]  Of the text, in points.
 * @property {string} [font='Arial']
 * @property {boolean} [bold]
 * @property {boolean} [hidden]
 * @property {string} [icon='Comment']  Of a note: 'Comment', 'Key', 'Note', 'Help', 'Insert' ...
 * @property {number} [replyTo]  The `id` of one on the page that this answers.
 * @property {string|null} [url]
 * @property {number|null} [page]  From 1.
 * @property {ImageData|ImageBitmap} [image]
 */

/**
 * What a signature says, and whether it is over the document as it is.
 * `intact` is about the bytes and the certificate that came with them; whether
 * that certificate is to be trusted is not asked of anyone.
 * @typedef {Object} PdfSignature
 * @property {string} field  The form field it is in.
 * @property {'approval'|'certification'|'timestamp'} kind
 * @property {boolean} intact  The bytes it was made over are unchanged.
 * @property {boolean} wholeFile  Those are all of the file: nothing was added since.
 * @property {string} signer  The certificate's name; `issuer` is who gave it out.
 * @property {string} issuer
 * @property {string} serial
 * @property {string} validFrom  Of the certificate, ISO 8601.
 * @property {string} validTo
 * @property {string} name  This and the next four are what the document says.
 * @property {string} reason
 * @property {string} location
 * @property {string} contact
 * @property {string} date
 * @property {string} signedAt  The time within the signature itself, or ''.
 * @property {string} digest  Its algorithm ('SHA256').
 * @property {number} coveredBytes  From the start of the file to the end of what it is over.
 * @property {string} problem  Why it is not intact, or ''.
 * @property {'nothing'|'fill'|'annotate'} [allows]  Of a certification: what may be done after it.
 * @property {{time: string, authority: string, intact: boolean}|null} timestamp
 *   When another party says the signature was there, within it.
 * @property {Array<{what: 'page'|'annotation'|'field'|'signature'|'document', how: 'added'|'removed'|'changed', page: number|null, name: string}>} changes
 *   What was added to the file since did. `name` is the field's, the
 *   annotation's type, or for 'document' the entry of its catalog ('Outlines',
 *   'Names'). Worked out when it is asked for.
 * @property {function(): PdfDocument} document  The document as it was signed.
 */

/**
 * How `PdfDocument.sign` signs. Without a box the signature is not seen on a
 * page.
 * @typedef {Object} PdfSigning
 * @property {string|ArrayBuffer|ArrayBufferView} certificate  A PKCS #12 file
 *   (.p12, .pfx) or PEM, as a path or its bytes, with the key.
 * @property {string|ArrayBuffer|ArrayBufferView} [key]  In PEM, when it is a file of its own.
 * @property {string} [password]  Of the certificate's file or the key.
 * @property {string} [name]  Left out, the certificate's.
 * @property {string} [reason]
 * @property {string} [location]
 * @property {string} [contact]
 * @property {string} [field]  An empty signature field of the form, which has a place of its own; or the name of a new one.
 * @property {number} [page=1]
 * @property {number} [x]
 * @property {number} [y]
 * @property {number} [width]
 * @property {number} [height]
 * @property {string} [text]  Shown in the box; left out, who signed, when, the reason and the location.
 * @property {ImageData|ImageBitmap} [image]  Shown beside the text: a handwritten name.
 * @property {'nothing'|'fill'|'annotate'} [certify]  As the first signature, says what may be done afterwards.
 * @property {string} [path]  Where the file goes; left out, the bytes are returned.
 */

/**
 * A part of a document, from `PdfDocument.read`.
 * @typedef {Object} PdfNode
 * @property {'document'|'section'|'paragraph'|'list'|'item'|'table'|'figure'|'note'|'quote'|'code'|'formula'} type
 * @property {string} [text]  A section's is its heading, a figure's the words in it. Not on a document, list or table.
 * @property {number} [level]  Of a section, from 1; of an item, how deep it is, from 0.
 * @property {string} [mark]  Of an item: its number, or '' for a bullet.
 * @property {string} [caption]  Of a table or figure, or ''.
 * @property {string} [alt]  What the file says a figure or formula shows, or ''.
 * @property {string[][]} [rows]  Of a table, all of one length.
 * @property {Array<Array<{text: string, across: number, down: number, header: boolean}>>} [cells]
 *   The same, with how many columns and rows each takes: 0 for one that another covers.
 * @property {number|null} [page]  Where it begins.
 * @property {Array<{page: number, x: number, y: number, width: number, height: number}>} [places]
 *   Its parts: a paragraph that goes on in the next column has two.
 * @property {PdfNode[]} [children]  Of a document, section or list.
 * @property {boolean} [tagged]  Of a document: it was told by the file's tags.
 * @property {function((HTMLCanvasElement|OffscreenCanvas|CanvasRenderingContext2D)=, Object=): (ImageData|{width: number, height: number, scale: number})} [render]
 *   Of a figure: draws it alone, as `PdfPage.render` does.
 * @property {function(): string} [svg]  Of a figure: the same as an SVG file,
 *   its shapes as paths, its text as text in the fonts' names (letters only its
 *   font knows as outlines), its caption as the title.
 * @property {function(): (PdfChart|null)} [chart]  Of a figure: the numbers a
 *   plot was drawn from; null where there are no axes that can be read. It takes
 *   one drawn as shapes, not a picture of one.
 */

/**
 * A plot read back into numbers, from a figure's `chart()`. The labels and ticks
 * of its axes give the scales, and its lines, marks and bars the values, as
 * exactly as they are drawn. Of several plots in one figure it is the largest.
 *
 * @example
 *   const [figure] = bro.pdf.open('paper.pdf').figures({ pages: [4] });
 *   for (const s of figure.chart()?.series ?? []) console.log(s.name, s.points);
 *
 * @typedef {Object} PdfChart
 * @property {PdfChartAxis} x
 * @property {PdfChartAxis} y
 * @property {Array<{name: string, type: 'line'|'points'|'bars', color: string, points: Array<Array<number|string>>}>} series
 *   `points` are [x, y]; on an axis of names, the name. `name` is the legend's, or ''.
 */

/**
 * @typedef {Object} PdfChartAxis
 * @property {string} title  Or ''.
 * @property {'linear'|'log'|'names'} scale
 * @property {number} [from]  The lowest number written on it.
 * @property {number} [to]  The highest.
 * @property {string[]} [names]  Instead of numbers.
 */

/**
 * From `PdfDocument.compare`. A `text` change has its words `before` and
 * `after`, and where they stand, a box to a line. Lines that stand on page
 * after page are compared as one, with '#' for their numbers and no places.
 * @typedef {Object} PdfComparison
 * @property {boolean} same
 * @property {boolean} whole  There was time for all of it.
 * @property {Array<{before: number|null, after: number|null}>} pages  Which page became which.
 * @property {Array<{how: 'added'|'removed'|'changed'|'moved', before: string, after: string, beforeAt: Array<{page: number, x: number, y: number, width: number, height: number}>, afterAt: Array<{page: number, x: number, y: number, width: number, height: number}>}>} text
 * @property {Array<{how: 'added'|'removed'|'changed'|'moved', beforeAt: {page: number, x: number, y: number, width: number, height: number}|null, afterAt: {page: number, x: number, y: number, width: number, height: number}|null}>} drawing
 */

/**
 * An opened PDF, from `bro.pdf.open`.
 */
class PdfDocument {
  /**
   * @readonly
   * @type {number}
   */
  pageCount;

  /**
   * How large every page is, in points as it is read: for a long document, much
   * quicker than asking page by page.
   * @readonly
   * @type {Array<{width: number, height: number}>}
   */
  pageSizes;

  /**
   * The PDF version it says it is ("1.7").
   * @type {string}
   */
  version;

  /** @type {boolean} */
  encrypted;

  /**
   * Its table of contents was damaged, and was made again from what is in it.
   * @type {boolean}
   */
  repaired;

  /**
   * What the file says of itself: `Title`, `Author`, `Subject`, `Keywords`,
   * `Creator`, `Producer`, and `CreationDate` and `ModDate` as ISO 8601. Only
   * those it has.
   * @type {Object<string, string>}
   */
  info;

  /**
   * The outline (bookmarks) in order, each with its depth from 0. `page` is
   * null for one that leads nowhere in the document, `url` for one that leads
   * nowhere else; `toX` and `toY` are where on the page.
   * @type {Array<{title: string, depth: number, page: number|null, toX?: number, toY?: number, url: string|null, open: boolean, bold: boolean, italic: boolean}>}
   */
  outline;

  /**
   * The form's fields, with what is filled in. A checkbox or radio button has
   * `checked`, and as its `value` what it stands for; each button of a radio
   * group is a field of the same name.
   * @type {Array<{name: string, label: string, type: 'text'|'checkbox'|'radio'|'button'|'choice'|'signature', value: string|string[]|null, checked?: boolean, signed?: boolean, options?: Array<{value: string, text: string}>, readOnly: boolean, required: boolean, multiline: boolean, maxLength?: number, page: number|null, x: number, y: number, width: number, height: number}>}
   */
  fields;

  /**
   * What was wrong with the file or could not be read of it, so far.
   * @type {string[]}
   */
  problems;

  /**
   * The signatures in the file as it was opened.
   * @type {PdfSignature[]}
   */
  signatures;

  /**
   * @param {number} number  From 1.
   * @returns {PdfPage}
   */
  page(number) {}

  /**
   * The text of all pages, or of some, with a form feed on a line of its own
   * between them.
   * @param {Object} [options]
   * @param {number[]} [options.pages]
   * @returns {string}
   */
  text(options) {}

  /**
   * The document as what it is made of: sections under their headings,
   * paragraphs whole across columns and pages, lists, tables, and figures with
   * their captions; without the lines that stand at the head or foot of page
   * after page. Told by the file's tags where it has good ones, and by how the
   * pages are set where not.
   *
   * In Markdown a figure is a link: `#page=N&rect=x,y,width,height`, or its
   * picture's path where `figures` names a folder.
   *
   * @example
   *   const paper = bro.pdf.open('paper.pdf');
   *   console.log(paper.read({ as: 'markdown', figures: 'paper-figures' }));
   *
   * @param {Object} [options]
   * @param {'tree'|'markdown'} [options.as='tree']
   * @param {number[]} [options.pages]
   * @param {boolean} [options.tags=true]  Whether the file's tags are heeded.
   * @param {boolean} [options.scan=false]  Pages that show no text of their own are read from their picture, some seconds each and five minutes in all; tags are not heeded then.
   * @param {string} [options.lang='en']  With `scan`: as for bro.ocr.read.
   * @param {string} [options.figures]  With 'markdown': a folder that every figure is written to, as figure-1.png and on.
   * @returns {PdfNode|string}  For 'tree' the node of type 'document'.
   */
  read(options) {}

  /**
   * The figures of `read()` alone, in order: pictures and drawings, with their
   * captions.
   * @example
   *   const [first] = pdf.figures({ pages: [3] });
   *   first.render(canvas, { scale: 3 });
   * @param {Object} [options]
   * @param {number[]} [options.pages]
   * @param {boolean} [options.tags=true]
   * @returns {PdfNode[]}
   */
  figures(options) {}

  /**
   * What is different in another version of the document. Text is compared as it
   * is read, so that words which only moved to another line or page are the
   * same; drawing is compared as it looks, text apart, page by page.
   * @param {PdfDocument} other  The later one.
   * @param {Object} [options]
   * @param {boolean} [options.drawing=true]  Pictures and drawings too, which takes longer.
   * @returns {PdfComparison}
   */
  compare(other, options) {}

  /**
   * The headings on the pages themselves, told by how they are set: for a
   * document without an `outline`. `level` is from 1 to 6.
   * @param {Object} [options]
   * @param {number[]} [options.pages]
   * @returns {Array<{text: string, level: number, page: number, x: number, y: number, width: number, height: number}>}
   */
  headings(options) {}

  /**
   * Every place a text occurs, across the ends of lines and through words
   * divided there. Any run of spaces matches any other.
   * @param {string} text
   * @param {Object} [options]
   * @param {boolean} [options.matchCase=false]
   * @param {boolean} [options.wholeWords=false]
   * @param {number[]} [options.pages]
   * @param {number} [options.max=1000]
   * @returns {Array<{page: number, line: number, text: string, context: string, boxes: PdfBox[]}>}
   *   `context` is the whole line or lines, `boxes` one for each.
   */
  search(text, options) {}

  /**
   * Fills in form fields by their `name`: a string for a text or a choice (its
   * `value` or its `text`), a boolean for a checkbox, the `value` of the button
   * that is to be on for a group of radio buttons, a list of strings for a
   * choice of several, null to empty one. A name there is no field of, or a
   * value it cannot have, throws before any is changed.
   * @param {Object<string, string|number|boolean|string[]|null>} values
   */
  fill(values) {}

  /**
   * Sets `Title`, `Author`, `Subject`, `Keywords`, `Creator`, `Producer` or an
   * entry of another name; null or '' takes one out.
   * @param {Object<string, string|null>} info
   */
  setInfo(info) {}

  /**
   * Leaves these pages, in this order: to move, take out (by leaving them out)
   * or double (by naming them twice) pages. Fields and bookmarks go with theirs.
   * Those doubled get no form fields.
   * @param {number[]} pages
   */
  arrange(pages) {}

  /**
   * Puts in an empty page, as large as the one before it unless told.
   * @param {Object} [options]
   * @param {number} [options.at]  The number it is to have; left out, the last.
   * @param {number} [options.width]  In points; A4 is 595 by 842.
   * @param {number} [options.height]
   * @returns {PdfPage}
   */
  addPage(options) {}

  /**
   * Puts in the pages of another document, with their annotations, form fields
   * (renamed where there is one of the name) and bookmarks.
   * @param {PdfDocument} document
   * @param {Object} [options]
   * @param {number[]} [options.pages]  Of the other; left out, all.
   * @param {number} [options.at]  The number the first is to have; left out, behind the last.
   */
  append(document, options) {}

  /**
   * A new document of some of the pages.
   * @param {number[]} pages
   * @returns {PdfDocument}
   */
  extract(pages) {}

  /**
   * Remembers the document as it is now, for `rewind`. It takes next to no
   * memory, and lasts until the document is closed.
   * @returns {number}
   */
  mark() {}

  /**
   * Makes the document what it was at a mark, whether that is behind or, after
   * another `rewind`, ahead: undo and redo.
   * @param {number} mark
   */
  rewind(mark) {}

  /**
   * The document as a file. It is encrypted as it was unless `password` or
   * `ownerPassword` is given, both '' for not at all.
   *
   * It is written anew, with nothing in it that was taken out; signatures do
   * not hold over that, and are left out. `incremental` keeps every byte of the
   * file as it was and puts the changes behind it, which is how a signed one is
   * saved when nothing is said.
   *
   * @param {Object} [options]
   * @param {string} [options.path]  Where to; left out, the bytes are returned.
   * @param {boolean} [options.incremental]
   * @param {string} [options.password]  Needed to open it.
   * @param {string} [options.ownerPassword]  Opens it with everything allowed.
   * @param {Array<'print'|'copy'|'modify'|'annotate'|'fill'|'assemble'>} [options.allow]  What the password alone lets a reader do; left out, all.
   * @returns {Uint8Array|string}  The bytes, or the path that was written.
   */
  save(options) {}

  /**
   * The document as a file, signed: over every byte of it, with SHA-256. One
   * that is signed already is added to, and its signatures go on holding. The
   * document that is open stays as it was; open what is returned to go on.
   * @param {PdfSigning} options
   * @returns {Uint8Array|string}  The bytes, or the path that was written.
   */
  sign(options) {}

  /**
   * Lets go of the file at once rather than when it is collected. Nothing can
   * be asked of it or its pages afterwards.
   */
  close() {}
}

/**
 * A page, from `pdf.page(number)`. It stays that page when others are put
 * before it; taken out of the document, it throws at everything.
 */
class PdfPage {
  /**
   * Where it is in the document now.
   * @readonly
   * @type {number}
   */
  number;

  /**
   * The number printed on it, where the file says ("iv", "A-3"), or ''.
   * @type {string}
   */
  label;

  /**
   * In points, as it is read.
   * @type {number}
   */
  width;

  /** @type {number} */
  height;

  /**
   * How far the page is turned to be read, in degrees; all places are already so.
   * @type {number}
   */
  rotation;

  /**
   * The text in reading order: columns one after another, a line to a line, an
   * empty one between paragraphs. The cells of a table's row, and what stands
   * wide apart on a line, have a tab between them.
   * @returns {string}
   */
  text() {}

  /**
   * Its words. `line` is an index into `lines()`; `size` is the font's in
   * points; `angle` is how far the line is turned, in degrees clockwise.
   * @param {Object} [options]
   * @param {boolean} [options.characters=false]  Adds `ends` (where each character ends, along the word from 0 to 1) and `rightToLeft`.
   * @returns {Array<{text: string, x: number, y: number, width: number, height: number, size: number, font: string, bold: boolean, italic: boolean, angle: number, hidden: boolean, line: number, ends?: number[], rightToLeft?: boolean}>}
   */
  words(options) {}

  /**
   * Its lines in reading order; `words` are indices into `words()`, and
   * `paragraph` is one into `paragraphs()`.
   * @returns {Array<{text: string, x: number, y: number, width: number, height: number, paragraph: number, words: number[]}>}
   */
  lines() {}

  /**
   * Its paragraphs, their lines joined and words divided between them made
   * whole. `role` is what one is to the document: a 'heading' has its `level`
   * from 1 to 6, an 'item' is of a list, 'header' and 'footer' are lines that
   * stand on page after page. `column` counts the page's columns from 0;
   * `table`, for what is in one, is an index into `tables()`.
   * @returns {Array<{text: string, role: 'text'|'heading'|'item'|'table'|'header'|'footer', level?: number, column: number, table?: number, x: number, y: number, width: number, height: number, size: number, font: string, bold: boolean, italic: boolean, lines: number[]}>}
   */
  paragraphs() {}

  /**
   * Its tables: those with ruled lines (`ruled`), then those whose columns only
   * line up. `rows` is the text of every cell, all rows of one length; `cells`
   * is the same with each one's place and how many columns (`across`) and rows
   * (`down`) it takes, 0 for one that a merged cell covers.
   * @returns {Array<{x: number, y: number, width: number, height: number, ruled: boolean, rows: string[][], cells: Array<Array<{text: string, x: number, y: number, width: number, height: number, across: number, down: number}>>}>}
   */
  tables() {}

  /**
   * Where pictures are drawn on it, and of how many pixels.
   * @returns {Array<{x: number, y: number, width: number, height: number, pixelWidth: number, pixelHeight: number}>}
   */
  pictures() {}

  /**
   * Its links: to a `page` of the document (`toX` and `toY` on it), or to a
   * `url`; the other is null.
   * @returns {Array<{x: number, y: number, width: number, height: number, page: number|null, toX?: number, toY?: number, url: string|null}>}
   */
  links() {}

  /**
   * How far the lines of a scan are turned, in degrees clockwise, up to 7 either
   * way; 0 for a straight page and for one without lines to tell by. `render`
   * takes it out with `straighten`.
   * @returns {number}
   */
  skew() {}

  /**
   * All that the page says, in one: text, Markdown, words with how sure each is,
   * lines and tables. A page without visible text is read from its picture.
   * @param {Object} [options]
   * @param {boolean} [options.scan]  True to read the picture though the page has text, false never to.
   * @param {string} [options.lang='en']  As for bro.ocr.read.
   * @returns {OcrResult}
   */
  read(options) {}

  /**
   * Draws the page. A canvas (or an OffscreenCanvas) is made the size of the
   * picture; a 2D context is drawn on where its transform puts it; with
   * neither, the pixels are returned.
   *
   * @param {HTMLCanvasElement|OffscreenCanvas|CanvasRenderingContext2D} [target]
   * @param {Object} [options]
   * @param {number} [options.scale=1]  Pixels to a point: 1 is 72 to the inch.
   * @param {number} [options.width]  The picture's width in pixels, instead of a scale.
   * @param {PdfBox} [options.region]  Only this part of the page.
   * @param {boolean} [options.annotations=true]  Its annotations and form fields too.
   * @param {boolean} [options.transparent=false]  No white paper under it.
   * @param {boolean} [options.overprint]  Whether inks set to print over others let those show through, as on a press. Left out, in a document made for one (PDF/X).
   * @param {boolean} [options.straighten=false]  Turned back by the page's `skew()`, about the picture's middle.
   * @param {boolean} [options.despeckle=false]  Without the dark specks that stand by themselves, smaller than a full stop. Both draw on white paper.
   * @returns {ImageData|{width: number, height: number, scale: number}}
   */
  render(target, options) {}

  /**
   * What is written on it, its links among it; form fields are `pdf.fields`.
   * @returns {PdfAnnotation[]}
   */
  annotations() {}

  /**
   * Writes something on it, or with an `id` changes what is there: a new `x`
   * and `y` moves it.
   * @param {PdfAnnotation} annotation
   * @returns {number}  Its id.
   */
  annotate(annotation) {}

  /**
   * Takes one away, with the answers to it.
   * @param {number} id
   */
  removeAnnotation(id) {}

  /**
   * Takes what is in some boxes out of the page, not only from sight:
   * characters leave the text, pixels the pictures, shapes are cut. An
   * annotation or form field that reaches into one goes whole. The document can
   * then only be saved as a new file.
   *
   * It is about this page: bookmarks, `info`, attached files and the same words
   * on other pages stay, and fonts keep the letters they have.
   *
   * @param {PdfBox|PdfBox[]|Object[]} boxes  Also what `search` gave for this page.
   * @param {Object} [options]
   * @param {string|null} [options.color='#000000']  Painted over them; null leaves empty paper.
   * @returns {{characters: number, pictures: number, shapes: number, annotations: number}}  How much went.
   */
  redact(boxes, options) {}

  /**
   * Turns it clockwise by a multiple of 90 degrees.
   * @param {number} [degrees=90]
   */
  rotate(degrees) {}

  /**
   * Shows only this part of it; without a box, all of its paper. What is
   * outside stays in the file.
   * @param {PdfBox} [box]
   */
  crop(box) {}
}

/**
 * A PDF being shown, from `bro.pdf.view`.
 */
class PdfView {
  /** @type {PdfDocument} */
  document;

  /**
   * What scrolls.
   * @type {HTMLElement}
   */
  element;

  /**
   * CSS pixels to a point. Setting it stops the pages from following the width.
   * @type {number}
   */
  scale;

  /**
   * The page that is shown.
   * @readonly
   * @type {number}
   */
  page;

  /**
   * The text that is selected, or ''.
   * @readonly
   * @type {string}
   */
  selection;

  /**
   * Where that is, a box to a line: as `annotate` and `redact` take them.
   * @readonly
   * @type {Array<{page: number, boxes: PdfBox[]}>}
   */
  selectionBoxes;

  /**
   * Whether the pointer selects text and follows links; false while an app does
   * something else with it.
   * @type {boolean}
   */
  selectable;

  /**
   * What `search` found last, as it is after changes too.
   * @readonly
   * @type {Array<{page: number, line: number, text: string, context: string, boxes: PdfBox[]}>}
   */
  found;

  /**
   * Whether a search is still going on in the background.
   * @readonly
   * @type {boolean}
   */
  searching;

  /**
   * Shows the document as it is after changes made to it.
   */
  update() {}

  /**
   * The page under a pointer event, or the nearest, and where on it in points
   * (outside of it too).
   * @param {MouseEvent} event
   * @returns {{page: number, x: number, y: number}|null}
   */
  place(event) {}

  /**
   * A page's element: positioned, and `scale` CSS pixels to a point.
   * @param {number} number
   * @returns {HTMLElement|null}
   */
  pageElement(number) {}

  /**
   * @param {number} number
   * @param {number} [y]  In points down the page.
   */
  goTo(number, y) {}

  /** Has the pages fit the width, now and as it changes. */
  fit() {}

  /**
   * Selects the text between two places; `word` counts the page's words in
   * reading order (`lines()`, each one's `words`). With nothing, selects none.
   * @param {{page: number, word: number, char?: number}} [first]
   * @param {{page: number, word: number, char?: number}} [last]
   */
  select(first, last) {}

  /**
   * Marks every place a text occurs and goes to the first from the page that is
   * shown on; '' takes the marks away. A short document is searched at once, a
   * long one goes on in the background: the array returned, which is `found`,
   * grows until `searching` is false, in the order of the pages. Options are
   * those of `PdfDocument.search`, `max` being 10000 unless told.
   * @param {string} text
   * @param {Object} [options]
   * @returns {Array<{page: number, line: number, text: string, context: string, boxes: PdfBox[]}>}
   */
  search(text, options) {}

  /** Takes the viewer out of its element, and closes the document unless it was given one. */
  close() {}
}
