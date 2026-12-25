/**
 * =============================================================================
 * bro.sheet - spreadsheets: xlsx and CSV
 * =============================================================================
 *
 * Workbooks with typed cells, dates, number formats, styles, tables, charts,
 * and formulas that are calculated here, so a written file shows its values at
 * once. In pages and Workers; paths follow the app's file access.
 *
 * Cells are named as in Excel ('B2', 'B2:D9', 'B:D', '2:9'), or by row and
 * column from 1.
 *
 * A cell's value is a number, a string, a boolean, a Date (UTC), null for an
 * empty cell, or `{ error: '#DIV/0!' }`. To write a cell, a string that starts
 * with `=` is a formula; `{ text: '=x' }` is that text, and `{ formula, range }`
 * a formula that fills a range. Formulas use the English names and commas.
 * Nearly all of Excel's functions are calculated, LET, LAMBDA, GROUPBY, PIVOTBY
 * and the others that spill among them. A formula with another function keeps the
 * value it had, and `calculate()` names it.
 *
 * Pivot tables, chart values, conditional formats, validation, and explaining and
 * checking formulas are in docs/sheet-data-api.js; putting rows and columns in and
 * out, moving charts, undo and evaluating a formula in docs/sheet-edit-api.js; .ods
 * and .xls files in docs/office-formats-api.js.
 *
 * An opened file keeps its styles, charts, pictures, comments and their threads,
 * pivot tables, slicers, timelines, sparklines, validation and conditional formats
 * when it is saved, those of newer Excels too; `highlights` and `validations` do not
 * list rules only those have. Macros are kept when it is saved as .xlsm. A formula
 * that names another workbook ([1]Rates!B2) stays with the value the file had; it is
 * not worked out here. What a slicer needs is not taken away: removing the sheet, rows
 * or columns of its pivot table throws. Styles by name, text with formats of its own in
 * a cell (until the cell is set), pictures in cells, chart sheets, form controls,
 * embedded objects, queries, names' comments and the workbook's protection stay as they
 * are. Chart sheets are not among `sheets`. What-if data tables become their values.
 *
 * @example
 *   bro.sheet.write('sales.xlsx', [{ item: 'Tea', price: 3.5, count: 4 }, { item: 'Cake', price: 5, count: 2 }]);
 *   const rows = bro.sheet.read('sales.xlsx');        // [{ item: 'Tea', price: 3.5, count: 4 }, ...]
 *
 *   const book = bro.sheet.open('sales.xlsx'), s = book.sheet(0);
 *   s.set('D1', 'total').set('D2', '=B2*C2').set('D3', '=B3*C3');
 *   s.style('D2:D3', { format: 'currency', bold: true });
 *   s.chart({ type: 'column', data: 'A1:C3', title: 'Sales', at: 'F2' });
 *   console.log(s.get('D2'));                          // 14
 *   book.save('sales.xlsx');
 */

/**
 * @typedef {Object} SheetStyle
 * @property {string} [font]
 * @property {number} [size] - points
 * @property {boolean} [bold]
 * @property {boolean} [italic]
 * @property {(boolean|string)} [underline] - or 'double'
 * @property {boolean} [strike]
 * @property {string} [color] - of the text, a CSS colour
 * @property {('super'|'sub')} [script]
 * @property {(string|null)} [fill] - the background
 * @property {(boolean|string|Object|null)} [border] - true, 'thin', 'medium', 'thick', 'dashed', 'dotted', 'double', { style, color }, or { left, right, top, bottom } of those
 * @property {string} [align] - 'left', 'center', 'right', 'justify'
 * @property {string} [valign] - 'top', 'middle', 'bottom'
 * @property {boolean} [wrap]
 * @property {number} [rotate] - degrees
 * @property {number} [indent]
 * @property {boolean} [shrink]
 * @property {string} [format] - an Excel number format ('#,##0.00', 'yyyy-mm-dd'), or number, integer, percent, currency, date, time, datetime, text, scientific, general
 * @property {boolean} [locked]
 * @property {boolean} [hidden] - the formula, on a protected sheet
 */

/**
 * @typedef {Object} SheetRowsOptions
 * @property {(boolean|Array<string>)} [header] - a header row; for objects their keys unless false, for arrays the names
 * @property {Array<(string|{key: string, name?: string})>} [columns] - which keys of the objects, and their titles
 * @property {(SheetStyle|null)} [headerStyle] - bold by default
 * @property {boolean} [formulas=true] - false: strings that start with `=` are text, for data from elsewhere
 */

/**
 * @typedef {Object} SheetChart
 * @property {string} [type='column'] - 'column', 'bar', 'line', 'area', 'pie', 'doughnut', 'scatter'
 * @property {(string|Array<Array<*>>)} [data] - rows of values, [['', '2023'], ['Tea', 4]], or a block with series names in its first row and categories (for scatter, x) in its first column; "Other!A1:C9" for another sheet's
 * @property {Array<{values: (string|Array<*>), name?: string, categories?: (string|Array<*>), color?: string}>} [series] - instead of `data`; ranges or values
 * @property {(string|Array<*>)} [categories] - for all `series`
 * @property {string} [title]
 * @property {string} [at] - the cell of its top left corner; right of the data by default
 * @property {number} [width=640] - pixels
 * @property {number} [height=360]
 * @property {(boolean|'percent')} [stacked]
 * @property {(boolean|string)} [legend] - 'right', 'left', 'top', 'bottom' or false
 * @property {(string|{title?: string, min?: number, max?: number, format?: string})} [x]
 * @property {(string|{title?: string, min?: number, max?: number, format?: string})} [y]
 * @property {(boolean|'percent')} [labels] - the values on the chart
 * @property {boolean} [markers] - on lines
 * @property {boolean} [smooth]
 * @property {boolean} [lines] - join a scatter's points
 * @property {Array<string>} [colors] - for `data`, one a series
 */

/**
 * @typedef {Object} SheetCalcReport
 * @property {number} formulas
 * @property {number} worked - how many were worked out this time
 * @property {number} errors - formulas whose value is an error
 * @property {Array<string>} unsupported - functions that are not calculated
 * @property {Array<string>} kept - cells that kept the value they had
 * @property {Array<string>} circular - cells that need their own value
 */

/** One cell, from `sheet.cell('B2')`. */
class Cell {
  /** @readonly @type {string} */
  ref;
  /** @type {(number|string|boolean|Date|null|{error: string})} */
  value;
  /** With its `=`, or null. @type {(string|null)} */
  formula;
  /** The number under a date. @readonly @type {(number|null)} */
  raw;
  /** As the number format shows it. @readonly @type {string} */
  text;
  /** Setting adds to the style there is. @type {SheetStyle} */
  style;
  /** The number format. @type {string} */
  format;
  /** An address, or '#Sheet2!A1' for a place in the workbook. @type {(string|null)} */
  link;
}

/** One sheet of a workbook. Methods without a result answer the sheet. */
class Sheet {
  /** Renaming follows into every formula. @type {string} */
  name;
  /** 'visible', 'hidden' or 'veryHidden' @type {string} */
  state;
  /** The range in use, or null. @readonly @type {(string|null)} */
  range;
  /** The last row in use. @readonly @type {number} */
  rowCount;
  /** @readonly @type {number} */
  columnCount;
  /** @param {(string|number)} ref - or a row, with `column` @param {number} [column] @returns {Cell} */
  cell(ref, column) {}
  /** A cell's value. @param {(string|number)} ref @param {number} [column] @returns {(number|string|boolean|Date|null|{error: string})} */
  get(ref, column) {}
  /** @param {(string|Array<number>)} ref - or [row, column] @param {*} value @param {SheetStyle} [style] @returns {Sheet} */
  set(ref, value, style) {}
  /** The values of a range, or of all that is in use. @param {string} [range] @returns {Array<Array<*>>} */
  rows(range) {}
  /** The rows under a header row as objects. @param {string} [range] @returns {Array<Object>} */
  objects(range) {}
  /** Writes arrays or objects from a cell on. @param {string} ref @param {Array<(Array<*>|Object)>} rows @param {SheetRowsOptions} [options] @returns {(string|null)} the range written */
  setRows(ref, rows, options) {}
  /** Writes rows below the last one, without a header. @param {Array<(Array<*>|Object)>} rows @param {SheetRowsOptions} [options] @returns {(string|null)} */
  append(rows, options) {}
  /** Empties a range, styles too. @param {string} [range] @returns {Sheet} */
  clear(range) {}
  /** Adds to the style of cells, whole columns ('B:D') or whole rows ('1:1'). @param {string} range @param {SheetStyle} style @returns {Sheet} */
  style(range, style) {}
  /** Sets a column's width (in characters) and more; without options answers them. @param {(string|number)} ref - 'B', 'B:D' or 2 @param {(number|{width?: (number|null), hidden?: boolean, outline?: number, style?: SheetStyle})} [options] */
  column(ref, options) {}
  /** The same of a row, its height in points. @param {number} row @param {(number|{height?: (number|null), hidden?: boolean, outline?: number, style?: SheetStyle})} [options] */
  row(row, options) {}
  /** Widths that fit what is shown. @param {string} [range] @returns {Sheet} */
  autoWidth(range) {}
  /** @param {string} range @returns {Sheet} */
  merge(range) {}
  /** @param {string} range @returns {Sheet} */
  unmerge(range) {}
  /** @readonly @type {Array<string>} */
  merges;
  /** Keeps the rows above and columns left of a cell in view ('A2': the first row); null for none. @param {(string|{rows?: number, columns?: number}|null)} ref @returns {Sheet} */
  freeze(ref) {}
  /** @readonly @type {(string|null)} */
  frozen;
  /** @type {boolean} */
  gridLines;
  /** Percent. @type {number} */
  zoom;
  /** Filter buttons on a range's first row; null for none. @param {(string|null)} [range] @returns {Sheet} */
  filter(range) {}
  /** @param {string} ref @param {(string|null)} url - or '#Sheet2!A1' @returns {Sheet} */
  link(ref, url) {}
  /**
   * Makes a range with a header an Excel table, which formulas can name: Sales[price].
   * @param {string} range
   * @param {{name?: string, style?: (string|null), filter?: boolean, banded?: boolean, totals?: Object<string, string>}} [options] - `totals` puts a row below: { price: 'sum' }, or average, count, countNums, max, min, stdDev, var
   * @returns {Sheet}
   */
  table(range, options) {}
  /** @readonly @type {Array<{name: string, range: string, columns: Array<string>, totals: boolean, style: (string|null)}>} */
  tables;
  /** @param {SheetChart} options @returns {Sheet} */
  chart(options) {}
  /** A picture with its corner at a cell. @param {string} ref @param {(string|Uint8Array)} data - a path, a data: URL or bytes of a PNG, JPEG, GIF, BMP or TIFF @param {{width?: number, height?: number, alt?: string}} [options] - pixels @returns {Sheet} */
  image(ref, data, options) {}
  /** @readonly @type {Array<{at: string, data: Uint8Array}>} */
  images;
  /** The range as a `bro.table` Table: columns of f64, bool or string, dates as milliseconds since 1970. @param {string} [range] @param {{header?: boolean}} [options] @returns {Table} */
  toTable(range, options) {}
  /** Writes a Table or TableSnapshot. @param {string} ref @param {Table} table @param {{header?: boolean, dates?: Array<string>}} [options] - `dates` are columns of milliseconds since 1970 @returns {number} the rows written */
  fromTable(ref, table, options) {}
  /** @param {{range?: string, delimiter?: string, safe?: boolean}} [options] - `safe` puts a ' before text a spreadsheet would run as a formula @returns {string} */
  toCSV(options) {}
}

/** A workbook. */
class Workbook {
  /** @readonly @type {Array<Sheet>} */
  sheets;
  /** The sheet shown first. @type {Sheet} */
  active;
  /** title, subject, creator, keywords, description, created @type {Object} */
  properties;
  /** @param {(string|number)} [which=0] - a name, or a place from 0 @returns {Sheet} */
  sheet(which) {}
  /** @param {string} name @returns {boolean} */
  has(name) {}
  /** @param {string} [name] @param {Array<(Array<*>|Object)>} [rows] @param {SheetRowsOptions} [options] @returns {Sheet} */
  add(name, rows, options) {}
  /** Formulas that named it become #REF!. @param {(string|number|Sheet)} which @returns {Workbook} */
  remove(which) {}
  /** Names a range or a formula; null forgets the name. @param {string} name @param {(string|null)} formula @returns {Workbook} */
  define(name, formula) {}
  /** @readonly @type {Object<string, string>} */
  names;
  /** Calculates the formulas that depend on what changed, or all. Reading a value and saving do this when something changed. @param {{all?: boolean}} [options] @returns {SheetCalcReport} */
  calculate(options) {}
  /** Writes .xlsx, .xlsm or .ods, or the active sheet as .csv or .tsv. @param {string} path */
  save(path) {}
  /** The xlsx's bytes, or an ods's. @param {{format?: ('xlsx'|'ods')}} [options] @returns {Uint8Array} */
  toBytes(options) {}
}

/** @param {(string|Uint8Array|ArrayBuffer)} source - a path to .xlsx, .xlsm, .ods, .xls, .csv or .tsv, or the bytes of one of the first four @param {{delimiter?: string, types?: boolean}} [options] - for CSV @returns {Workbook} */
bro.sheet.open = function(source, options) {};

/** An empty workbook. @param {{date1904?: boolean}} [options] @returns {Workbook} */
bro.sheet.create = function(options) {};

/** A workbook of rows, or of { sheet name: rows }, its columns fitted and header frozen. @param {(Array<(Array<*>|Object)>|Object)} data @param {SheetRowsOptions} [options] @returns {Workbook} */
bro.sheet.from = function(data, options) {};

/** A workbook of CSV. Numbers, true and false, and ISO dates become such cells unless `types` is false; the delimiter is found when not given. @param {(string|Uint8Array)} text @param {{delimiter?: string, types?: boolean, name?: string}} [options] @returns {Workbook} */
bro.sheet.csv = function(text, options) {};

/** The rows of a file's sheet as objects, or as arrays with `header: false`. @param {(string|Uint8Array|ArrayBuffer)} source @param {{sheet?: (string|number), range?: string, header?: boolean}} [options] @returns {Array<(Object|Array<*>)>} */
bro.sheet.read = function(source, options) {};

/** `from(data, options).save(path)`. @param {string} path @param {(Array<(Array<*>|Object)>|Object)} data @param {SheetRowsOptions} [options] */
bro.sheet.write = function(path, data, options) {};

/** A number or Date as an Excel number format shows it. @param {(number|Date)} value @param {string} code @returns {string} */
bro.sheet.format = function(value, code) {};

/** 28 is 'AB'. @param {number} n @returns {string} */
bro.sheet.columnName = function(n) {};

/** 'AB' is 28. @param {string} name @returns {number} */
bro.sheet.columnNumber = function(name) {};

bro.sheet.Workbook = Workbook;
bro.sheet.Sheet = Sheet;
bro.sheet.Cell = Cell;
