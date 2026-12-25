/**
 * =============================================================================
 * bro.doc - Word documents (docx)
 * =============================================================================
 *
 * A document is a list of blocks. It is written from blocks or from HTML, and
 * read into blocks, HTML or text. In pages and Workers; paths follow the app's
 * file access. Lengths are points; pictures are in CSS pixels.
 *
 * Reading takes tracked changes as accepted and puts a text box's content after
 * the paragraph it hangs from, unless its options ask for more.
 *
 * Other formats (odt, rtf, epub, Markdown, PDF, doc, mail) are read and written by
 * the same calls: docs/office-formats-api.js.
 *
 * @example
 *   bro.doc.write('letter.docx', '<h1>Hello</h1><p>Some <b>bold</b> text.</p><ul><li>one</li><li>two</li></ul>');
 *
 *   bro.doc.write('report.docx', [
 *     { type: 'heading', level: 1, text: 'Report' },
 *     { type: 'paragraph', runs: ['See ', { text: 'the site', link: 'https://example.com' }, '.'] },
 *     { type: 'table', header: ['Item', 'Price'], rows: [['Tea', '3.50'], ['Cake', { text: '5.00', fill: '#FFF2CC' }]] },
 *   ], { page: { size: 'Letter', margin: 72 }, footer: 'Page {page} of {pages}' });
 *
 *   const d = bro.doc.read('report.docx');
 *   console.log(d.text(), d.html());
 *   d.blocks.push({ type: 'paragraph', text: 'Added.' });
 *   bro.doc.write('report.docx', d);
 *
 * @example
 *   const now = new Date();
 *   bro.doc.write('review.docx', [
 *     { type: 'paragraph', runs: ['The ', { text: 'second', changes: [{ kind: 'delete', author: 'Ann', date: now }] }, { text: 'third', comments: ['1'], changes: [{ kind: 'insert', author: 'Ann', date: now }] }, ' try.'] },
 *     { type: 'paragraph', runs: ['As ', { ref: 'fig-a' }, ' shows, ', { latex: 'E = mc^2' }, '.'] },
 *     { type: 'image', image: 'a.png' }, { type: 'caption', id: 'fig-a', text: 'Energy' },
 *     { type: 'list', items: [{ check: true, text: 'Measured' }, { check: false, text: 'Written up' }] },
 *     { type: 'section', start: 'continuous', columns: 2 }, { type: 'paragraph', text: 'In two columns.' },
 *   ], { comments: [{ id: '1', author: 'Bob', text: 'Sure?', replies: [{ author: 'Ann', text: 'Yes.' }] }] });
 *   const r = bro.doc.read('review.docx', { changes: true });
 *
 * @example
 *   // Word numbers the headings; the chart can be edited in Word.
 *   bro.doc.write('plan.docx', [
 *     { type: 'toc' }, { type: 'heading', level: 1, text: 'Preface', numbered: false },
 *     { type: 'heading', level: 1, text: 'Sales' }, { type: 'heading', level: 2, id: 'tea', text: 'Tea' },
 *     { type: 'chart', chart: { type: 'column', title: 'Tea', data: [['', '2025', '2026'], ['Green', 4, 5], ['Black', 7, 6]] }, width: 480 },
 *     { type: 'paragraph', runs: ['See ', { ref: 'tea', show: 'number' }, '.'] },
 *   ], { numbering: ['Chapter %1', '%1.%2'], language: 'en-GB' });
 */

/**
 * A piece of a paragraph: text, a picture, a formula, a box to tick, a field or a
 * footnote. A string is `{ text }`; a line end in it is a line break.
 * @typedef {Object} DocRun
 * @property {string} [text]
 * @property {boolean} [bold]
 * @property {boolean} [italic]
 * @property {boolean} [underline]
 * @property {boolean} [strike]
 * @property {boolean} [code]
 * @property {boolean} [caps]
 * @property {boolean} [smallCaps]
 * @property {string} [color] - a CSS colour
 * @property {string} [background]
 * @property {string} [font]
 * @property {number} [size] - points
 * @property {('super'|'sub')} [script]
 * @property {string} [link] - an address, or '#id' of a block
 * @property {string} [style] - the name of a character style
 * @property {(string|Uint8Array)} [image] - a path, a data: URL or bytes of a PNG, JPEG, GIF, BMP or TIFF; read as bytes
 * @property {Object} [chart] - as SheetChart in docs/sheet-api.js, with values and no ranges: { type, data: [['', '2025'], ['Tea', 4]] } or { type, categories, series: [{ name, values, color }] }, and title, stacked, legend, labels, x, y; read as the latter. `size`, `color` and `font` are its text's
 * @property {number} [width] - of the picture, or a chart (576 by 346 without); one alone keeps its shape, and it is never wider than the page
 * @property {number} [height]
 * @property {string} [alt]
 * @property {('page'|'pages'|'date')} [field] - the page's number, the number of pages, or the day
 * @property {(string|Array<DocRun>)} [note] - a footnote
 * @property {string} [math] - a formula as MathML, whose `alttext` is its LaTeX when it was read
 * @property {string} [latex] - a formula to write, instead of `math`
 * @property {boolean} [display] - the formula on a line of its own
 * @property {boolean} [check] - a box to tick, ticked or not; read with '\u2611' or '\u2610' as its `text`
 * @property {string} [instr] - any other field, as Word writes it ('SEQ Table \\* ARABIC'); `text` is what it last said
 * @property {string} [ref] - the `id` of a block to refer to: its text, or a caption's label and number
 * @property {('page'|'number')} [show] - of `ref`: the page it is on, or a numbered paragraph's number. Word works those out; until then `text` stands there
 * @property {Array<string>} [comments] - the ids of the comments it is under
 * @property {Array<DocChange>} [changes]
 */

/**
 * A tracked change. On a run it is of its text or, with 'format', of its looks; on a
 * paragraph it is of its end or its looks; on a table's row 'insert' or 'delete'.
 * @typedef {Object} DocChange
 * @property {('insert'|'delete'|'moveFrom'|'moveTo'|'format')} kind
 * @property {string} author
 * @property {Date} [date]
 * @property {string} [move] - the same for both ends of a move
 * @property {Object} [was] - the looks before a 'format'
 */

/**
 * @typedef {Object} DocComment
 * @property {string} id - what `DocRun.comments` names; replies need none
 * @property {string} author
 * @property {string} [initials]
 * @property {Date} [date]
 * @property {string} text
 * @property {boolean} [done]
 * @property {Array<DocComment>} [replies]
 */

/**
 * A block. `type` decides which of the others it has:
 * paragraph and heading (`level` 1 to 6) have `runs` or `text`;
 * list has `items`, each text, runs, blocks (a nested list among them), `{ blocks }`,
 * or `{ check, text }` for a task, which is read as a run with `check` before the text;
 * table has `rows` of cells, each text, runs, blocks or a DocCell;
 * image has `image`, `width`, `height`, `alt`; quote has `blocks`; code has `text`;
 * toc (a table of contents of the headings), rule, pageBreak and columnBreak need nothing;
 * chart has `chart`, `width`, `height`, `alt`; math has `latex` or `math`; caption has `label`, `text`, and is numbered by its label;
 * figures lists the captions with a `label`; textbox has `blocks`, `width`, `height`,
 * `float`, or `x` and `y` on the page; section begins a part of the document with a
 * `page` and `columns` of its own, and stands between blocks of the document itself.
 *
 * Read, a caption is a paragraph of the style 'caption' with a SEQ field, a math block
 * one with a run that has `display`, a chart one with a run that has `chart`. What the
 * document gathers from itself is its lines, paragraphs that each say in `listing` what
 * they are lines of; written, lines one after the other with an equal `listing` are the
 * field again, which Word works out anew. In a new file a chart of a kind that is not
 * written becomes the nearest that is, one of several kinds is of its first; one that did
 * not change stays as it is in its file.
 * @typedef {Object} DocBlock
 * @property {string} type - 'paragraph', 'heading', 'list', 'table', 'image', 'chart', 'quote', 'code', 'rule', 'pageBreak', 'toc', 'math', 'caption', 'figures', 'textbox', 'section', 'columnBreak'
 * @property {(Array<(string|DocRun)>|string)} [runs]
 * @property {string} [text]
 * @property {number} [level]
 * @property {boolean} [numbered=true] - false: a heading without a number where `numbering` gives its level one
 * @property {{kind: ('contents'|'figures'|'tables'|'index'|'sources'), levels?: number, label?: string, instr?: string}} [listing] - of a paragraph; `label` is that of the captions listed, `levels` the headings', `instr` the field as Word writes it
 * @property {string} [id] - what links go to
 * @property {string} [style] - a paragraph style's name
 * @property {string} [align] - 'left', 'center', 'right', 'justify'
 * @property {number} [indent]
 * @property {number} [firstIndent] - less than 0 hangs
 * @property {number} [before] - space above
 * @property {number} [after]
 * @property {number} [line] - line spacing, 1 for single
 * @property {string} [fill]
 * @property {boolean} [keepNext]
 * @property {boolean} [pageBreakBefore]
 * @property {boolean} [ordered]
 * @property {(number|string)} [start] - an ordered list's first number; or where a section begins: 'page' (the usual), 'continuous', 'even', 'odd', 'column'
 * @property {string} [format] - an ordered list's: '1', 'a', 'A', 'i', 'I'
 * @property {Array<*>} [items]
 * @property {Array<(Array<*>|{header?: boolean, cells: Array<*>})>} [rows] - a header row is repeated on each page
 * @property {Array<*>} [header] - a table's header cells
 * @property {Array<number>} [widths] - of columns
 * @property {boolean} [border=true]
 * @property {string} [caption]
 * @property {number} [levels=3] - of a toc
 * @property {string} [title] - of a toc or figures
 * @property {Array<DocBlock>} [blocks]
 * @property {string} [label='Figure'] - of a caption or figures; 'Table', 'Equation' or any other
 * @property {string} [separator=': '] - between a caption's number and its text
 * @property {Object} [page] - of a section, as in DocOptions; that of the one before without it
 * @property {(number|{count: number, gap?: number, line?: boolean})} [columns=1] - of a section; `gap` is 36
 * @property {('left'|'center'|'right')} [float] - a text box beside the text; without it, `x` or `y` it stands in line
 * @property {number} [x]
 * @property {number} [y]
 * @property {boolean} [wrap=true] - false: a floating text box lies over the text
 * @property {Array<DocChange>} [changes] - of a paragraph; also of a row, `{ cells, changes }`
 */

/**
 * @typedef {Object} DocCell
 * @property {string} [text] - or `runs`, or `blocks`
 * @property {Array<(string|DocRun)>} [runs]
 * @property {Array<DocBlock>} [blocks]
 * @property {number} [colspan]
 * @property {number} [rowspan]
 * @property {string} [fill]
 * @property {string} [align]
 * @property {string} [valign] - 'top', 'middle', 'bottom'
 * @property {boolean} [header] - bold
 */

/**
 * What the headings of a level are numbered by: a text in which %1 to %6 are the numbers
 * of the levels, or this; null for a level without numbers.
 * @typedef {Object} DocNumbering
 * @property {string} [text] - '%1.%2' for the second level when not given
 * @property {string} [format='1'] - of the level's own number: '1', 'a', 'A', 'i', 'I'
 * @property {number} [start=1]
 * @property {boolean} [legal] - the numbers of the levels above are 1, 2, 3 here, whatever their format
 */

/**
 * @typedef {Object} DocOptions
 * @property {(boolean|Array<(string|DocNumbering|null)>)} [numbering] - headings numbered by the document, level by level; true for 1, 1.1, 1.1.1. In a docx it is Word's list of several levels, which the heading styles are in; text, HTML and the other formats have the numbers as text
 * @property {string} [language] - 'en-GB'; what the text is spelled and read aloud in
 * @property {{size?: (string|Array<number>), landscape?: boolean, margin?: (number|string|{top?: number, right?: number, bottom?: number, left?: number})}} [page] - A4 with margins of 72 by default; also A3, A5, Letter, Legal or [width, height]
 * @property {(number|{count: number, gap?: number, line?: boolean})} [columns=1] - up to the first section block
 * @property {Array<DocComment>} [comments]
 * @property {(string|Array<DocBlock>)} [header] - text, HTML or blocks, for all sections; {page} and {pages} in text are the numbers
 * @property {(string|Array<DocBlock>)} [footer]
 * @property {(string|Array<DocBlock>)} [firstHeader] - the first page's own; '' for none on it
 * @property {(string|Array<DocBlock>)} [firstFooter]
 * @property {Object<string, Object>} [styles] - by name ('Normal', 'Heading 1', 'Title', 'Quote', or new ones): the keys of DocRun and DocBlock for looks, `basedOn`, and `character: true` for a style of runs
 * @property {{title?: string, subject?: string, creator?: string, keywords?: string, description?: string}} [properties]
 * @property {string} [base] - the folder pictures in HTML are relative to
 * @property {boolean} [unbind] - content controls whose text was changed are no longer bound to the file's data
 * @property {boolean} [drop] - a changed block may lose what blocks do not say (see below), instead of an error
 */

/**
 * A document that was read. It can be changed and written again, into the file it
 * came from: comments, bookmarks, notes, themes, sections, tracked changes and
 * macros (for a .docm) stay. A block that did not change is written as it was; one
 * that did keeps those of its looks that did not change, its content controls, and the
 * settings of its form fields. A changed block with tracked changes is refused when
 * the file was read without `changes`: true has them in the blocks, false accepts them.
 * New text in a control that is bound to data is refused unless written with `unbind`.
 * A run with an empty text stands for a control or field without any. Hidden text, a
 * control inside another, and one around a page break or a text box cannot stay in a
 * paragraph (or the outer control) that is changed: that is an error unless written
 * with `drop`. Controls around rows and cells stay around them. A text box keeps its
 * place, size and colours, whatever its block says. The blocks alone, not the whole answer, make a
 * new file.
 * @typedef {Object} DocContent
 * @property {Array<DocBlock>} blocks
 * @property {Object} properties
 * @property {Array<(string|DocNumbering|null)>} [numbering] - of a docx's headings, by their styles or by themselves; change it, or take it away, and the file is written with that
 * @property {string} [language] - the one most of the text is in, of a docx, odt or epub
 * @property {Object} page - of the first section
 * @property {{count: number, gap: number, line?: boolean}} [columns] - of the first section, when it has several
 * @property {Array<DocComment>} [comments]
 * @property {Object<string, Object>} styles - those in use
 * @property {Array<DocBlock>} [header]
 * @property {Array<DocBlock>} [footer]
 * @property {function(Object=): string} html - `html({ page: true })` is a whole page
 * @property {function(): string} text
 */

/** @param {(string|Uint8Array|ArrayBuffer)} source - a path or bytes @param {{changes?: boolean, boxes?: boolean}} [options] - `changes`, for a docx, gives tracked changes, not their outcome, and false accepts them for good where a block is changed; `boxes`, for a docx or an odt, gives text boxes as 'textbox' blocks @returns {DocContent} */
bro.doc.read = function(source, options) {};

/** Writes a docx, or what the path's ending says. @param {string} path @param {(string|Array<DocBlock>|DocContent)} content - HTML, blocks, or what `read` answered @param {DocOptions} [options] */
bro.doc.write = function(path, content, options) {};

/** The same as bytes. @param {(string|Array<DocBlock>|DocContent)} content @param {DocOptions} [options] @returns {Uint8Array} */
bro.doc.toBytes = function(content, options) {};

/**
 * HTML as blocks: the usual elements, and of inline styles colours, fonts, sizes,
 * alignment, margins and page breaks. `data-style` names a paragraph style and
 * `<span data-field="page">` is a field. `<math>` is a formula, a checkbox a box to
 * tick, an element with `column-count` a section with columns, and `<ins>` and `<del>`
 * with `data-author` are tracked changes. Style sheets are not applied.
 * @param {string} html
 * @param {{base?: string}} [options]
 * @returns {Array<DocBlock>}
 */
bro.doc.fromHTML = function(html, options) {};

/** @param {(Array<DocBlock>|DocContent)} content @param {{page?: boolean, changes?: boolean}} [options] - `page`: a whole page, not only the body; `changes`: tracked changes as <ins> and <del>, not their outcome @returns {string} */
bro.doc.toHTML = function(content, options) {};

/** @param {(Array<DocBlock>|DocContent)} content @returns {string} */
bro.doc.toText = function(content) {};
