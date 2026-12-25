/**
 * =============================================================================
 * bro.sheet - changing a workbook: rows and columns, charts, undo
 * =============================================================================
 *
 * The parts of `bro.sheet` (docs/sheet-api.js) an app that edits workbooks needs:
 * rows, columns and cells put in and taken out, with everything that names them
 * following; charts and pictures moved, resized and removed; earlier states to go
 * back to; formulas worked out without a cell; and how conditional formats come
 * out, for drawing them.
 *
 * What follows a change of rows and columns: formulas and names of the whole
 * workbook, merged cells, links, tables, filters, conditional formats, validations,
 * charts and pictures with the ranges they show, pivot tables and their sources,
 * page breaks, frozen panes, column widths, and the comments of an opened file. A
 * reference to cells that went becomes `#REF!`; a chart of them keeps the values it
 * showed. New rows and columns look like those before them. What would tear a
 * merged range, a table, an array formula or a pivot table apart throws, and then
 * nothing has changed.
 *
 * @example
 *   const book = bro.sheet.open('sales.xlsx'), s = book.sheet(0), before = book.mark();
 *   s.insertRows(5, 2).deleteColumns('C');
 *   s.moveChart(0, { at: 'H2', width: 480, height: 300 });
 *   console.log(s.evaluate('SUM(B2:B9)*1.2'));
 *   book.rewind(before);                               // as if none of it had been
 *
 * @example
 *   try { s.set('B2', '=SUM(A1:A3'); }
 *   catch (e) { console.log(e.reason, 'at', e.position); }   // a ')' is missing after SUM at 10
 */

/**
 * @typedef {Object} SheetPlace
 * @property {string} [at] - the cell of the top left corner
 * @property {number} [dx] - pixels right of that cell's corner
 * @property {number} [dy]
 * @property {number} [width] - pixels
 * @property {number} [height]
 */

/**
 * How conditional formats come out for a cell. Parts of it are left out where no
 * rule gives them.
 * @typedef {Object} SheetHighlighted
 * @property {SheetStyle} [style] - over the cell's own; a colour scale's colour is its `fill`
 * @property {{at: number, size: number, axis: number, color: string}} [bar] - a data bar: where it begins, how long it is and where zero is, as parts of the cell's width
 * @property {{set: string, index: number, count: number}} [icon] - which of a set of `count`, 0 for the lowest
 * @property {boolean} [only] - the value is not shown beside the bar or icon
 */

/** Puts rows in before a row, counted from 1. @param {number} row @param {number} [count=1] @returns {Sheet} */
bro.sheet.Sheet.prototype.insertRows = function(row, count) {};

/** @param {number} row @param {number} [count=1] @returns {Sheet} */
bro.sheet.Sheet.prototype.deleteRows = function(row, count) {};

/** Puts columns in before a column. One put into a table gets a header of its own. @param {(string|number)} column - 'C' or 3 @param {number} [count=1] @returns {Sheet} */
bro.sheet.Sheet.prototype.insertColumns = function(column, count) {};

/** @param {(string|number)} column @param {number} [count=1] @returns {Sheet} */
bro.sheet.Sheet.prototype.deleteColumns = function(column, count) {};

/** Puts empty cells in where a range is; what was there and after it moves along. @param {string} range @param {('down'|'right')} [shift='down'] @returns {Sheet} */
bro.sheet.Sheet.prototype.insertCells = function(range, shift) {};

/** Takes a range's cells out; what is after them moves into their place. @param {string} range @param {('up'|'left')} [shift='up'] @returns {Sheet} */
bro.sheet.Sheet.prototype.deleteCells = function(range, shift) {};

/**
 * What a formula comes to as if it stood in a cell, which it is not written to:
 * a value, or rows of values. Dates are their numbers. A text that is no formula
 * throws as in `set`.
 * @param {string} formula - with or without its `=`
 * @param {string} [at='A1']
 * @returns {(number|string|boolean|null|{error: string}|Array<Array<*>>)}
 */
bro.sheet.Sheet.prototype.evaluate = function(formula, at) {};

/** What the conditional formats make of a cell, or null; for a range, rows of those. Cheap to ask cell by cell. @param {(string|number)} ref - or a row, with `column` @param {number} [column] @returns {(SheetHighlighted|null|Array<Array<(SheetHighlighted|null)>>)} */
bro.sheet.Sheet.prototype.highlighted = function(ref, column) {};

/** Moves or resizes the chart at a place in `charts`, whose entries have `at`, `dx`, `dy`, `width` and `height`. @param {number} index @param {SheetPlace} place @returns {Sheet} */
bro.sheet.Sheet.prototype.moveChart = function(index, place) {};

/** @param {number} index @returns {Sheet} */
bro.sheet.Sheet.prototype.removeChart = function(index) {};

/** The same for a place in `images`. @param {number} index @param {SheetPlace} place @returns {Sheet} */
bro.sheet.Sheet.prototype.moveImage = function(index, place) {};

/** @param {number} index @returns {Sheet} */
bro.sheet.Sheet.prototype.removeImage = function(index) {};

/**
 * Remembers the workbook as it is now, for `rewind`. States share what is the same
 * in them, so one costs little more than what changed since the last.
 * @returns {number}
 */
bro.sheet.Workbook.prototype.mark = function() {};

/** Makes the workbook what it was at a mark, whether that is behind or, after another `rewind`, ahead: undo and redo. Its sheets are the same objects. @param {number} mark @returns {Workbook} */
bro.sheet.Workbook.prototype.rewind = function(mark) {};
