/**
 * =============================================================================
 * bro.ocr - The text in pictures
 * =============================================================================
 *
 * Reads printed text in a picture: a scanned page, a screenshot, a photograph
 * of a page. It uses no trained model. The lines of the page are found and
 * turned level, the font each is set in is looked for among the fonts installed
 * on this machine, and letters drawn in that font are held against the ink,
 * with a language's letter sequences and words to settle what looks alike. What
 * was read for certain then teaches how this page prints its letters, and the
 * page is read again with those.
 *
 * What that means for what it can do:
 * - A font that is not installed is read by the one most like it, less well the
 *   less alike they are. A decorative one is not read.
 * - Handwriting is not read, nor are signs and labels in photographs of scenes:
 *   text is expected in level lines on a flat ground, turned by at most seven
 *   degrees. A page on its side has to be turned first. A page photographed at
 *   an angle or curved is read badly.
 * - Latin letters only; no formulas, and nothing written from right to left.
 * - The picture has to be sharp and large, as a clean scan at 300 to the inch is:
 *   there the words come out right, with a wrong comma or digit here and there
 *   in a font with serifs. Some blur, a small turn or JPEG cost next to nothing;
 *   150 to the inch, turned and with grain, costs up to one letter in ten. Strong
 *   blur and grain together, or a very strong blur, are read as rubbish where
 *   they ought to be refused.
 * - Where letters look the same (l, I and 1 in some fonts), the language
 *   decides, so codes and serial numbers deserve a second look.
 *
 * `confidence` says how sure a word is. It ranks words, and is not a measured
 * probability of being right.
 *
 * The first call on a machine draws the letters of many fonts and takes longer
 * than those after it. A call stops reading after about 25 seconds; `complete` is
 * false then. Of a page on which too little can be told apart nothing is
 * returned, and `refused` says why.
 *
 * @example
 *   const page = bro.ocr.read('scans/letter.png');
 *   console.log(page.text);
 *   for (const w of page.words) if (w.confidence < 0.6) console.log('unsure:', w.text, w.x, w.y);
 *
 * @example
 *   // What is on the screen now, and where to click.
 *   const save = bro.ocr.read().words.find((w) => w.text === 'Save');
 *
 * @example
 *   const pdf = bro.pdf.open('scan.pdf');
 *   console.log(pdf.page(1).read({ scan: true }).markdown);
 */

/**
 * Reads a picture.
 *
 * @param {string|ImageData|ImageBitmap|HTMLCanvasElement|OffscreenCanvas|PdfPage} [source]
 *   A path, pixels, a canvas with a 2D context, or a page of `bro.pdf.open`,
 *   which is read from its picture. Left out, the app's own window as it is now.
 * @param {Object} [options]
 * @param {string} [options.lang='en']  'en', 'de', 'fr' or 'es', or several:
 *   'en+de'. Any other that the machine has a Hunspell dictionary for works from
 *   that alone. For all of them such a dictionary (LibreOffice brings some) makes
 *   reading surer.
 * @returns {OcrResult}
 */
bro.ocr.read = function (source, options) {};

/**
 * Places are in the picture's pixels from its top left; of a PDF's page, in
 * points. On a page that was turned, a box stands level around the middle of
 * what it is of.
 *
 * @typedef {Object} OcrResult
 * @property {string} text  In reading order, columns one after another, an empty
 *   line between paragraphs and tabs between the cells of a row.
 * @property {string} markdown  With headings, lists and tables.
 * @property {Array<OcrWord>} words
 * @property {Array<OcrLine>} lines
 * @property {Array<OcrTable>} tables
 * @property {number} skew  Degrees clockwise the page was turned by.
 * @property {boolean} scanned  False when a PDF's page gave its own text.
 * @property {boolean} complete  False when time ran out.
 * @property {string|null} refused  Why nothing is said of a page that cannot be
 *   read: too small, too blurred, or in letters like none known here. Null for
 *   one that was read, and for one with nothing on it.
 * @property {OcrPicture|null} picture  How the picture was judged; null when a
 *   PDF's page gave its own text.
 */

/**
 * Estimates, in the picture's own pixels (of a PDF's page: as it was drawn to be read).
 *
 * @typedef {Object} OcrPicture
 * @property {number} letterHeight  Of small letters such as x.
 * @property {number} stroke  How wide the strokes are.
 * @property {number} blur  How far edges are spread: a gaussian's deviation.
 * @property {number} noise  The paper's grain; 1 is as strong as the ink.
 * @property {number} dpi  Pixels to the inch, if the text is 10.5 points large.
 * @property {number} misfit  The share of the ink that the letters read leave
 *   unexplained: small where a font fits, 1 where none does, 0 where none was tried.
 */

/**
 * @typedef {Object} OcrWord
 * @property {string} text
 * @property {number} x
 * @property {number} y
 * @property {number} width
 * @property {number} height
 * @property {number} confidence  From 0 to 1.
 * @property {number} size  Of the font.
 * @property {string} font  The installed font it was read by.
 * @property {boolean} bold
 * @property {boolean} italic
 * @property {number} line  Its place in `lines`.
 */

/**
 * @typedef {Object} OcrLine
 * @property {string} text
 * @property {number} x
 * @property {number} y
 * @property {number} width
 * @property {number} height
 * @property {number} confidence  The mean of its words'.
 * @property {Array<number>} words  Their places in `words`.
 */

/**
 * @typedef {Object} OcrTable
 * @property {number} x
 * @property {number} y
 * @property {number} width
 * @property {number} height
 * @property {boolean} ruled  Told by its lines, not by how its columns stand.
 * @property {Array<Array<string>>} rows
 */
