/**
 * =============================================================================
 * bro.slides - PowerPoint presentations (pptx)
 * =============================================================================
 *
 * Writes slides with titles, text, pictures, shapes, lines, tables, charts, notes,
 * transitions and builds (what comes in at each click), and reads those of a file. In pages and Workers; paths follow the app's file
 * access. Places and sizes are inches (or strings such as '3cm') from the
 * slide's top left corner, text sizes and line widths points. A slide is 13.333
 * by 7.5 inches unless `size` says otherwise.
 *
 * What `read` answered can be changed and written again. It goes back into the
 * file it came from: masters, layouts, themes, charts, comments, animations and
 * macros (for a .pptm) stay, and in a slide only what was changed is new, so other
 * text keeps its looks. A string in place of a title or a text changes the words in
 * which the two differ, and what is read as paragraphs can have its runs changed:
 * fields such as the slide's number and formulas between them stay, and the
 * animations of a paragraph follow it, or go with it. Paragraphs that are all new in
 * place of ones with a formula are refused. New slides use that file's layouts, and one that is there
 * twice (`{ ...deck.slides[0], title: 'Again' }`) is a copy. A list of slides
 * alone, not the whole answer, makes a new file, and with `template` puts them on
 * the masters and layouts of another.
 *
 * A chart on a slide has its numbers in a workbook inside the file, where
 * PowerPoint edits them. A chart of a kind that is not written here stays as it is
 * in its file and cannot be put into another.
 *
 * An .odp is read and written, and a .ppt read, by the same calls:
 * docs/office-formats-api.js.
 *
 * @example
 *   bro.slides.write('talk.pptx', [
 *     { title: 'Our year', subtitle: 'In four slides', notes: 'Say hello.' },
 *     { title: 'What we did', content: ['Built it', { text: 'in two parts', level: 1 }, 'Shipped it'] },
 *     { title: 'Numbers', items: [
 *       { table: [['Item', 'Count'], ['Tea', 4]], x: 0.7, y: 1.8, w: 5 },
 *       { image: 'chart.png', x: 6.5, y: 1.8, w: 6 },
 *       { shape: 'roundRect', x: 0.7, y: 5, w: 3, h: 1, fill: '#70AD47', text: 'Up 12%' },
 *       { x: 4, y: 5.5, x2: 6, y2: 5.5, color: '#404040', width: 2, end: true },
 *     ] },
 *   ]);
 *   const deck = bro.slides.read('talk.pptx');
 *   console.log(deck.slides[0].title, deck.slides[0].notes, deck.text());
 *   deck.slides[0].title = 'Our best year';
 *   deck.slides[2].items[0].table.push(['Cake', 7]);
 *   bro.slides.write('talk.pptx', deck);
 *
 *   // A chart that wipes in at a click, after the points one by one; on the company's masters.
 *   const chart = { chart: { type: 'column', data: [['', '2025'], ['Tea', 4], ['Cake', 7]] }, x: 7, y: 1.8, w: 5.5, h: 4.5 };
 *   bro.slides.write('plan.pptx', [{
 *     title: 'Plan', content: ['Bake', 'Brew'], items: [chart], transition: 'fade',
 *     builds: [{ item: 'content', how: 'fade', by: 'paragraph' }, { item: chart, how: 'wipe' }],
 *   }], { template: 'company.potx' });
 */

/**
 * Text is a string (a paragraph for each line) or a list of paragraphs: strings,
 * lists of runs, or these.
 * @typedef {Object} SlideParagraph
 * @property {string} [text]
 * @property {Array<(string|SlideRun)>} [runs] - instead of `text`
 * @property {number} [level] - 0 to 8
 * @property {(boolean|string)} [bullet] - true, a character, 'number', or false for none; a slide's `content` has them already
 * @property {string} [align] - 'left', 'center', 'right', 'justify'
 * @property {number} [line] - line spacing, 1 for single
 * @property {number} [before] - space above, points
 * @property {number} [after]
 */

/**
 * @typedef {Object} SlideRun
 * @property {string} text
 * @property {boolean} [bold]
 * @property {boolean} [italic]
 * @property {boolean} [underline]
 * @property {boolean} [strike]
 * @property {number} [size]
 * @property {string} [color]
 * @property {string} [font]
 * @property {('super'|'sub')} [script]
 * @property {string} [link]
 */

/**
 * Something on a slide: `text`, an `image`, a `shape` (with or without text), a
 * `table`, a `chart`, or a line from x, y to x2, y2. The looks of SlideParagraph
 * and SlideRun apply to all its text; of a chart's, size, color and font.
 * @typedef {Object} SlideItem
 * @property {(number|string)} [x]
 * @property {(number|string)} [y]
 * @property {(number|string)} [w]
 * @property {(number|string)} [h]
 * @property {number} [rotate] - degrees
 * @property {(string|Array<(string|SlideParagraph)>)} [text]
 * @property {string} [valign] - 'top', 'middle', 'bottom'
 * @property {(number|string)} [padding]
 * @property {(string|null)} [fill]
 * @property {(string|{color?: string, width?: number, dash?: string, start?: boolean, end?: boolean})} [line] - the outline
 * @property {(string|Uint8Array)} [image] - a path, a data: URL or bytes of a PNG, JPEG, GIF, BMP or TIFF
 * @property {('contain'|'cover')} [fit] - how a picture fills w by h; stretched without it
 * @property {string} [alt] - what it shows, for those who cannot see it
 * @property {string} [name] - in the selection pane; the transition 'move' takes shapes whose names are equal and begin with '!!' for the same one
 * @property {Object} [chart] - as SheetChart in docs/sheet-api.js, with values and no ranges: { type, data: [['', '2025'], ['Tea', 4]] } or { type, categories, series: [{ name, values, color }] }, and title, stacked, legend, labels, x, y; read as the latter
 * @property {string} [shape] - one of `bro.slides.shapes`
 * @property {(number|string)} [x2] - a line's end
 * @property {(number|string)} [y2]
 * @property {string} [color] - of the text, or of a line
 * @property {number} [width] - of a line
 * @property {string} [dash] - 'dash', 'dot', 'lgDash', 'dashDot'
 * @property {boolean} [start] - an arrow head at a line's start
 * @property {boolean} [end]
 * @property {Array<Array<*>>} [table] - rows of text or { text, runs, colspan, rowspan, fill, align, valign, bold, italic, color, size, font }, the looks of a read one being those all of its text has
 * @property {Array<number>} [widths] - of the table's columns
 * @property {boolean} [header=true] - the table's first row is one
 * @property {string} [headerFill]
 * @property {string} [lineColor]
 * @property {boolean} [banded]
 */

/**
 * What an item does while the slide is shown, in their order. Read ones that are not
 * among `bro.slides.builds` have `how` 'other', 'emphasis' or 'path', and stay as
 * they are in their file.
 * @typedef {Object} SlideBuild
 * @property {('title'|'subtitle'|'content'|number|SlideItem)} item - which; a number is the place in `items`, as builds are read. Items of a group move with all of it
 * @property {('appear'|'fade'|'wipe'|'rise'|'grow'|'fly')} how
 * @property {'paragraph'} [by] - a text's paragraphs one after the other
 * @property {Array<number>} [paragraphs] - only these, [first, last] from 0
 * @property {('click'|'with'|'after')} [start='click'] - at a click, together with the build before, or when that has ended
 * @property {number} [duration=500] - milliseconds
 * @property {number} [delay] - milliseconds
 * @property {boolean} [out] - it leaves instead
 */

/**
 * @typedef {Object} SlideTransition
 * @property {string} [type='none'] - one of `bro.slides.transitions`; 'move' is PowerPoint's Morph
 * @property {string} [direction] - for push, wipe, cover and uncover 'left', 'right', 'up' or 'down', for cover and uncover also 'left-up' and so on, for split and zoom 'in' or 'out'
 * @property {number} [duration] - milliseconds
 * @property {number} [advance] - go on by itself after so many milliseconds
 * @property {boolean} [click=true] - go on at a click
 */

/**
 * @typedef {Object} Slide
 * @property {(string|Object)} [title] - text, or { text, color, size, x, y, w, h, ... }
 * @property {(string|Object)} [subtitle] - makes it a title slide
 * @property {Object} [frames] - of a read slide only, and not written: `{ title, subtitle, content }`, those there are as `{ text: SlideParagraphs, x, y, w, h, valign }`, without a place where the layout's is taken
 * @property {(string|Array<(string|SlideParagraph)>|Object)} [content] - bulleted text under the title; read as SlideParagraphs
 * @property {Array<SlideItem>} [items]
 * @property {string} [notes]
 * @property {(string|Uint8Array)} [background] - a colour or a picture
 * @property {string} [color] - of the title and content
 * @property {boolean} [hidden]
 * @property {(string|SlideTransition)} [transition] - how it comes: a type, or more about it; read as a SlideTransition
 * @property {Array<SlideBuild>} [builds]
 * @property {string} [layout] - when read: the name of its layout; a new slide in a file that was read, or on a template, can name one of that file's
 */

/**
 * @typedef {Object} SlidesOptions
 * @property {(string|Array<number>)} [size='16:9'] - '4:3', '16:10' or [width, height]
 * @property {string} [font='Calibri']
 * @property {string} [titleFont]
 * @property {(string|Uint8Array|ArrayBuffer|Object)} [template] - a .pptx or .potx, or what `read` answered for one: the slides go on its masters and layouts, without its own slides, and have its size unless `size` is given. The size, font and titleFont above are for files without one
 * @property {string} [color]
 * @property {{title?: string, subject?: string, creator?: string, keywords?: string, description?: string}} [properties]
 */

/** `layouts` are the names of a .pptx file's. @param {(string|Uint8Array|ArrayBuffer)} source - a path or bytes @returns {{size: Array<number>, properties: Object, slides: Array<Slide>, layouts?: Array<string>, text: function(): string}} */
bro.slides.read = function(source) {};

/** @param {string} path @param {(Array<Slide>|{slides: Array<Slide>})} slides - or what `read` answered @param {SlidesOptions} [options] */
bro.slides.write = function(path, slides, options) {};

/** The same as bytes. @param {(Array<Slide>|{slides: Array<Slide>})} slides @param {SlidesOptions} [options] @returns {Uint8Array} */
bro.slides.toBytes = function(slides, options) {};

/** The names of the shapes. @readonly @type {Array<string>} */
bro.slides.shapes;

/** The names of the transitions. @readonly @type {Array<string>} */
bro.slides.transitions;

/** The names of the builds, a SlideBuild's `how`. @readonly @type {Array<string>} */
bro.slides.builds;
