/**
 * =============================================================================
 * bro.sheet, bro.doc, bro.slides - other files than Office's own
 * =============================================================================
 *
 * What opens or writes an xlsx, a docx or a pptx does the same with these. A file
 * is told by its bytes, and one to be written by its name:
 *
 *   bro.sheet   .ods both ways; .xls (Excel 97 to 2003) read
 *   bro.doc     .odt, .rtf, .epub, .html, .md, .txt both ways; .pdf written;
 *               .doc (Word 97 to 2003), .eml and .msg (mail) read
 *   bro.slides  .odp both ways; .ppt (PowerPoint 97 to 2003) read
 *
 * What was read is the same in all of them, so reading one and writing another
 * converts it. As bytes, the format is said: `toBytes(content, { format: 'odt' })`,
 * `book.toBytes({ format: 'ods' })`; and `read(bytes, { format: 'md' })` for the
 * two that nothing in the bytes tells, 'md' and 'txt'.
 *
 * What a format has no place for is left out. Tracked changes are written as accepted
 * everywhere but in a .docx. An .odt has comments with their replies, formulas, boxes to
 * tick, references, numbered captions, text boxes and sections with columns, both ways
 * (`boxes` of `read` is for it as well); a list of figures is its text. Charts are charts
 * in .docx and .odt, and tables elsewhere. But for a .docx and an .odt there
 * are no comments, and references and captions are their text. HTML, Markdown, .epub and
 * .pdf have formulas and boxes to tick too. Markdown has a formula between dollar
 * signs, or two of them for one on its own line. An .ods has the cells, formulas, looks, pictures,
 * names, charts, conditional formats and validation; a pivot is the cells it made. A
 * chart in one follows its cells, and one on an .odp's slide has its numbers with it.
 * An .odp has no builds and transitions. A file that is encrypted, or older than
 * Office 97, is refused with an Error that says so.
 *
 * @example
 *   bro.doc.write('letter.docx', bro.doc.read('letter.doc'));
 *   bro.sheet.open('old.xls').save('new.xlsx');
 *   bro.slides.write('talk.odp', bro.slides.read('talk.ppt'));
 *   bro.doc.write('report.pdf', bro.doc.read('report.docx'));
 *
 * @example
 *   const blocks = bro.doc.fromMarkdown('# Title\n\nSome **bold** text[^1].\n\n[^1]: A note.');
 *   bro.doc.write('book.epub', blocks, { properties: { title: 'A book', creator: 'Ann' }, language: 'en', cover: 'cover.jpg' });
 *
 * @example
 *   const m = bro.doc.read('message.msg');
 *   console.log(m.mail.from.address, m.mail.subject, m.text());
 *   for (const a of m.mail.attachments) console.log(a.name, a.type, a.data && a.data.length);
 */

/**
 * What `read` answers for an .eml or a .msg has `mail` beside its `blocks`.
 * @typedef {Object} DocMail
 * @property {string} subject
 * @property {({name: string, address: string}|null)} from
 * @property {Array<{name: string, address: string}>} to
 * @property {Array<{name: string, address: string}>} cc
 * @property {(Date|null)} date
 * @property {Array<{name: string, type: string, data?: Uint8Array, message?: DocContent}>} attachments - `message` for one that is a message in a .msg
 */

/**
 * Options of `write` and `toBytes` for an .epub, beside DocOptions.
 * @typedef {Object} EpubOptions
 * @property {number} [split=1] - headings up to this level begin a file of their own
 * @property {number} [levels=3] - headings in the list of contents
 * @property {string} [language='en']
 * @property {(string|Uint8Array)} [cover] - a picture
 * @property {string} [css] - added to the book's style sheet
 * @property {string} [identifier] - an ISBN or the like; a new one is made without it
 * @property {Array<{family: string, source: (string|Uint8Array), bold?: boolean, italic?: boolean}>} [fonts] - TrueType, OpenType or WOFF files to put in the book for the text in that `font`; one that says it may not be embedded is refused
 * @property {boolean} [accessible] - refuse pictures without an `alt`; '' is that of one that only decorates
 */

/**
 * What `read` answers for an .epub has these beside its `blocks`. A chapter begins
 * with a 'pageBreak', and a note stands where it is referred to.
 * @typedef {Object} EpubBook
 * @property {Array<{text: string, level: number, link?: string}>} contents - the book's own list; `link` is '#id' of a block
 * @property {string} [language]
 * @property {Uint8Array} [cover]
 */

/**
 * Markdown as blocks: CommonMark with tables, ~~strikes~~, footnotes and task
 * lists. HTML in it is read as `fromHTML` does.
 * @param {string} text
 * @param {{base?: string}} [options] - the folder pictures are relative to
 * @returns {Array<DocBlock>}
 */
bro.doc.fromMarkdown = function(text, options) {};

/**
 * @param {(Array<DocBlock>|DocContent)} content
 * @param {{images?: function(Uint8Array, number): string}} [options] - `images` answers the address of a picture that is bytes, given its number; without it they are data: URLs
 * @returns {string}
 */
bro.doc.toMarkdown = function(content, options) {};

/**
 * A document as pages: its paper, margins, headers and footers, notes at the foot
 * of their page, and a table of contents with page numbers. It is laid out by
 * `bro.pdf.print` in the page that calls it, whose own style sheets apply to it
 * as well (it is a `div.bro-doc`, there only during the call), so not in a Worker.
 * @param {(string|Array<DocBlock>|DocContent)} content
 * @param {DocOptions} [options]
 * @returns {Uint8Array}
 */
bro.doc.toPDF = function(content, options) {};
