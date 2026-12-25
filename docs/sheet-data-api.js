/**
 * =============================================================================
 * bro.sheet - what a workbook says: pivots, charts, rules and formulas
 * =============================================================================
 *
 * The parts of `bro.sheet` (docs/sheet-api.js) that look at a workbook as data:
 * pivot tables made and read, the values behind charts, conditional formats and
 * validations as the objects they were given as, how a value came to be, and
 * what looks like a mistake. All of it works on workbooks opened from a file too.
 *
 * `calculate()` works out only the formulas that depend on what changed; large
 * sheets are worked out on several threads. `calculate({ all: true })` does all.
 * A circle of formulas is named in `circular`; with `book.iterate` set, as the
 * file may say itself, it is gone round until it stands still.
 *
 * @example
 *   const book = bro.sheet.open('sales.xlsx');
 *   for (const f of book.check()) console.log(f.kind, f.sheet, f.range, f.message);
 *   console.log(JSON.stringify(book.sheet('Summary').explain('D9'), null, 2));
 *
 * @example
 *   book.add('Pivot').pivot('A3', { source: 'Data!A1:F999', rows: 'region', columns: 'year', values: { field: 'sales', as: 'sum' } });
 *   book.save('sales.xlsx');
 *
 * @example
 *   s.highlight('C2:C99', { when: '>', value: 100, style: { bold: true, color: 'darkred' } })
 *    .highlight('D2:D99', { scale: ['#F8696B', '#FFEB84', '#63BE7B'] })
 *    .validate('B2:B99', { list: ['Tea', 'Cake'], message: 'Tea or Cake' });
 *   s.chart({ type: 'line', data: [['', '2023', '2024'], ['Tea', 1, 2], ['Cake', 3, 4]], at: 'H2' });
 */

/**
 * @typedef {Object} PivotOptions
 * @property {string} source - a range with a header row ('Data!A1:F99') or a table's name
 * @property {(string|Array<string>)} rows - names of the source's columns
 * @property {(string|Array<string>)} [columns]
 * @property {(string|PivotValue|Array<(string|PivotValue)>)} values
 * @property {Array<(string|{field: string, value?: *})>} [filters] - above the pivot; `value` is the one item it is of
 * @property {string} [name]
 * @property {string} [style='PivotStyleLight16']
 * @property {boolean} [rowTotals=true] - the column of totals at the right
 * @property {boolean} [columnTotals=true] - the row of totals at the end
 */

/**
 * @typedef {Object} PivotValue
 * @property {string} field
 * @property {string} [as='sum'] - 'sum', 'count', 'average', 'max', 'min', 'product', 'countNums', 'stdDev', 'stdDevp', 'var', 'varp'
 * @property {string} [show] - 'percentOfTotal', 'percentOfRow', 'percentOfColumn'
 * @property {string} [name]
 */

/**
 * A conditional format. It has one of `when`, `formula`, `scale`, `bars`, `icons`,
 * `top`, `bottom`, `average` and `date`. A place in `at` is a number, 'min', 'max',
 * '50%' (of the way from least to most), '50p' (a percentile) or a formula with `=`.
 * @typedef {Object} SheetRule
 * @property {string} [when] - '>', '>=', '<', '<=', '=', '<>', 'between', 'notBetween', 'contains', 'notContains', 'begins', 'ends', 'blank', 'notBlank', 'error', 'notError', 'duplicate', 'unique'
 * @property {*} [value] - what it is compared with; [low, high] for between
 * @property {string} [formula] - as for the first cell of the range
 * @property {Array<string>} [scale] - two or three colours
 * @property {string} [bars] - a colour
 * @property {string} [icons] - a set of Excel's: '3Arrows', '3TrafficLights1', '4Rating', '5Quarters', ...
 * @property {Array<(number|string)>} [at] - where the colours, bars or icons begin
 * @property {boolean} [only] - bars or icons without the value
 * @property {boolean} [reverse] - icons the other way round
 * @property {number} [top] - the highest so many
 * @property {number} [bottom]
 * @property {boolean} [percent] - of `top` or `bottom`
 * @property {('above'|'below')} [average]
 * @property {string} [date] - 'today', 'yesterday', 'tomorrow', 'last7Days', 'thisWeek', 'lastWeek', 'nextWeek', 'thisMonth', 'lastMonth', 'nextMonth'
 * @property {SheetStyle} [style] - a yellow background where left out
 * @property {boolean} [stop] - rules after it do not count where it holds
 */

/**
 * What may be typed into cells: a `list`, a `formula` that must hold, or a `type`
 * with limits.
 * @typedef {Object} SheetValidation
 * @property {(Array<string>|string)} [list] - the choices, or the range they are in
 * @property {string} [formula]
 * @property {string} [type] - 'whole', 'decimal', 'date', 'time', 'textLength'
 * @property {(number|Date|string)} [min]
 * @property {(number|Date|string)} [max]
 * @property {string} [when] - instead of limits, as in SheetRule, with `value`
 * @property {*} [value]
 * @property {string} [message] - shown for what is refused
 * @property {string} [prompt] - shown when the cell is chosen
 * @property {string} [title]
 * @property {('stop'|'warning'|'information')} [severity='stop']
 * @property {boolean} [blank=true] - an empty cell is allowed
 * @property {boolean} [dropdown=true]
 */

/**
 * A step of how a value came to be.
 * @typedef {Object} SheetExplanation
 * @property {string} [at] - the cell or range it is
 * @property {string} [formula] - of that cell
 * @property {string} [text] - the part of the formula
 * @property {*} [value]
 * @property {string} [note] - 'the cell is empty', 'the condition holds', ...
 * @property {Array<SheetExplanation>} [steps] - what it was made of; of an IF only the way it took
 */

/**
 * @typedef {Object} SheetFinding
 * @property {('pattern'|'text'|'constant'|'empty'|'hidden'|'short'|'error')} kind - a formula unlike its neighbours; a number stored as text; a number typed over a formula; a reference to an empty cell; a sum over hidden rows; a sum that stops before a number; a formula whose value is an error that begins there
 * @property {string} sheet
 * @property {string} range
 * @property {string} message
 */

/** Makes a pivot table with its corner at a cell, worked out at once. @param {string} ref @param {PivotOptions} options @returns {Sheet} */
bro.sheet.Sheet.prototype.pivot = function(ref, options) {};

/** The sheet's pivot tables, those of the file first. @readonly @type {Array<{name: string, range: string, source: string, rows: Array<string>, columns: Array<string>, values: Array<PivotValue>, filters: Array<{field: string, value?: *}>}>} */
bro.sheet.Sheet.prototype.pivots;

/** Works out the pivots made here from what their sources have now; saving does so too. Those of a file are worked out by Excel. @returns {Workbook} */
bro.sheet.Workbook.prototype.refreshPivots = function() {};

/** The charts with the values they show: `data` and `labels` of each series, beside the ranges they are from ('' for values in the chart itself). @readonly @type {Array<{at: string, type: string, title: string, series: Array<{name: string, values: string, categories: string, data: Array<(number|null)>, labels: Array<*>, color?: string, type?: string}>, x?: Object, y?: Object, stacked?: (boolean|string), legend?: (string|boolean)}>} */
bro.sheet.Sheet.prototype.charts;

/** Adds a conditional format. @param {string} range @param {SheetRule} rule @returns {Sheet} */
bro.sheet.Sheet.prototype.highlight = function(range, rule) {};

/** The conditional formats in order, each with its `ref`. @readonly @type {Array<SheetRule>} */
bro.sheet.Sheet.prototype.highlights;

/** Takes away those that touch a range, or all. @param {string} [range] @returns {Sheet} */
bro.sheet.Sheet.prototype.clearHighlights = function(range) {};

/** @param {string} range @param {SheetValidation} rule @returns {Sheet} */
bro.sheet.Sheet.prototype.validate = function(range, rule) {};

/** The validations, each with its `ref`. @readonly @type {Array<SheetValidation>} */
bro.sheet.Sheet.prototype.validations;

/** Takes away those that touch a range, or all. @param {string} [range] @returns {Sheet} */
bro.sheet.Sheet.prototype.clearValidations = function(range) {};

/** How a cell's value came to be, step by step. @param {string} ref @returns {SheetExplanation} */
bro.sheet.Sheet.prototype.explain = function(ref) {};

/** What looks like a mistake in the workbook. The same thing down a column is one finding. @returns {Array<SheetFinding>} */
bro.sheet.Workbook.prototype.check = function() {};

/** Lets formulas that need their own value go round, at most `iterations` times (100) or until nothing changes by more than `change` (0.001); null for not. @type {({iterations?: number, change?: number}|null)} */
bro.sheet.Workbook.prototype.iterate;
