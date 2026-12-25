// bro.sheet (docs/sheet-api.js): workbooks. The cells are in a SheetBook
// (native_sheet_book.cpp); this file has the sheets around them and the xlsx
// parts they are kept in.

(function () {
    const office = globalThis.__bro_office;
    const P = office.sheetParts;
    const { NS, HEAD, esc, el, textEl, xmlns, kids, kid, textOf, serialize, Package } = office;
    const { needRef, parseRef, refName, areaName, colName, colNumber } = P;

    const TYPE = 'application/vnd.openxmlformats-officedocument.spreadsheetml.';
    const isPlain = (v) => v !== null && typeof v === 'object' && !Array.isArray(v) && !(v instanceof Date);
    // A range, a cell, or [row, column] from 1, or (row, column).
    const at = (ref, c) => {
        if (typeof ref === 'number' && typeof c === 'number') return needRef(refName(ref - 1, c - 1));
        if (Array.isArray(ref)) return needRef(refName(ref[0] - 1, ref[1] - 1));
        return needRef(ref);
    };

    class Cell {
        constructor(sheet, r, c) {
            this.sheet = sheet;
            this.row = r + 1;
            this.col = c + 1;
        }
        get ref() { return refName(this.row - 1, this.col - 1); }
        get value() { return this.sheet.get(this.row, this.col); }
        set value(v) { this.sheet._put(this.row - 1, this.col - 1, v, true); }
        get formula() { return this.sheet._book._cells.formula(this.sheet._index, this.row - 1, this.col - 1); }
        set formula(v) { this.sheet._put(this.row - 1, this.col - 1, v === null ? null : { formula: v }, true); }
        get raw() { return this.sheet._book._cells.raw(this.sheet._index, this.row - 1, this.col - 1); }
        get style() { return { ...this.sheet._book._styles.get(this._styleId) }; }
        set style(s) { this.sheet.style(this.ref, s); }
        get format() { return this.style.format || ''; }
        set format(f) { this.sheet.style(this.ref, { format: f }); }
        get text() {
            this.sheet._book._calculated();
            return this.sheet._book._cells.text(this.sheet._index, this.row - 1, this.col - 1, this.format);
        }
        get link() { return this.sheet._links.get(this.ref) || null; }
        set link(url) { this.sheet.link(this.ref, url); }
        get _styleId() { return this.sheet._book._cells.style(this.sheet._index, this.row - 1, this.col - 1); }
    }

    // What <worksheet> holds, in the order it must.
    const ORDER = ['sheetPr', 'dimension', 'sheetViews', 'sheetFormatPr', 'cols', 'sheetData', 'sheetCalcPr', 'sheetProtection', 'protectedRanges', 'scenarios', 'autoFilter', 'sortState', 'dataConsolidate', 'customSheetViews', 'mergeCells', 'phoneticPr',
        'conditionalFormatting', 'dataValidations', 'hyperlinks', 'printOptions', 'pageMargins', 'pageSetup', 'headerFooter', 'rowBreaks', 'colBreaks', 'customProperties', 'cellWatches', 'ignoredErrors', 'drawing', 'legacyDrawing', 'legacyDrawingHF',
        'picture', 'oleObjects', 'controls', 'webPublishItems', 'tableParts', 'extLst'];
    // Of those, what is carried from a file as it was.
    const KEPT = ['sheetPr', 'sheetFormatPr', 'sheetProtection', 'protectedRanges', 'printOptions', 'pageMargins', 'pageSetup', 'headerFooter', 'rowBreaks', 'colBreaks', 'ignoredErrors', 'legacyDrawing', 'legacyDrawingHF'];
    // The same, byte for byte: they have extensions and names of their own in them.
    const TAKEN = ['sheetCalcPr', 'scenarios', 'sortState', 'dataConsolidate', 'customSheetViews', 'phoneticPr', 'customProperties', 'cellWatches', 'picture', 'oleObjects', 'controls', 'webPublishItems'];
    // What is taken of <workbook> so.
    const BOOK_TAKEN = ['fileSharing', 'workbookProtection', 'functionGroups', 'oleSize', 'customWorkbookViews', 'webPublishing', 'fileRecoveryPr', 'webPublishObjects'];
    // And the parts a workbook is related to that go along as they were.
    const CARRIED = /^(?:theme|xmlMaps|pivotCacheDefinition|externalLink|slicerCache|timelineCache|person|sheetMetadata|connections|customXml|powerPivotData|rd[A-Z]\w*|rich[A-Z]\w*)$/;
    const DATA_MODEL = '{FCE2AD5D-F65C-4FA6-A056-5C36A1767C68}';

    class Sheet {
        constructor(book, name) {
            this._book = book;
            this._name = name;
            this._cols = new Map();  // by number: { width, hidden, style, outline }
            this._merges = [];
            this._links = new Map();
            this._tips = new Map();  // of links: { area, display, tooltip }
            this._frozen = null;
            this._view = {};
            this._panes = null;      // of the file's view: { frozen, xml }
            this._views = [];        // the file's further views, as XML
            this._tables = [];
            this._charts = [];
            this._images = [];
            this._filter = null;
            this._rules = [];        // conditional formatting, as XML
            this._validations = [];
            this._ext = [];          // extensions: newer rules, sparklines, slicers
            this._kept = new Map();
            this._part = null;       // of the file it came from
            this._declared = '';     // by that part's root
            this._id = 0;            // its number there, which slicers know it by
            this.state = 'visible';
        }
        get _index() {
            const i = this._book.sheets.indexOf(this);
            if (i < 0) throw new Error("sheet '" + this._name + "' was removed from its workbook");
            return i;
        }
        get _cells() { return this._book._cells; }
        get name() { return this._name; }
        set name(v) {
            const name = this._book._checkName(v, this);
            this._cells.renameSheet(this._index, name);
            this._name = name;
        }

        // ---- cells
        cell(ref, col) {
            const a = at(ref, col);
            return new Cell(this, a.r0, a.c0);
        }
        get(ref, col) {
            const a = at(ref, col);
            this._book._calculated();
            return this._cells.get(this._index, a.r0, a.c0);
        }
        set(ref, value, style) {
            const a = at(ref);
            this._put(a.r0, a.c0, value, true);
            if (style) this.style(refName(a.r0, a.c0), style);
            return this;
        }
        _put(r, c, value, formulas) {
            this._book._sync();
            this._book._stale = true;
            if (this._cells.set(this._index, r, c, value, formulas)) this._dateFormat(r, c);
        }
        // A date in a cell with a format of its own keeps the rest of it.
        _dateFormat(r, c) {
            const raw = this._cells.raw(this._index, r, c), id = this._cells.style(this._index, r, c);
            const next = this._book._styles.over(id, { format: raw === Math.floor(raw) ? 'yyyy-mm-dd' : 'yyyy-mm-dd hh:mm' });
            this._cells.setStyle(this._index, r, c, r, c, next);
        }
        clear(ref) {
            const a = ref === undefined ? { r0: 0, c0: 0, r1: P.MAX_ROW - 1, c1: P.MAX_COL - 1 } : at(ref);
            this._cells.clear(this._index, a.r0, a.c0, a.r1, a.c1);
            this._book._stale = true;
            return this;
        }
        // The range that holds something, or null.
        get range() {
            const u = this._cells.used(this._index);
            return u ? areaName({ r0: u[0], c0: u[1], r1: u[2], c1: u[3] }) : null;
        }
        get rowCount() {
            const u = this._cells.used(this._index);
            return u ? u[2] + 1 : 0;
        }
        get columnCount() {
            const u = this._cells.used(this._index);
            return u ? u[3] + 1 : 0;
        }
        // A given range, cut to what is used; without one, all that is.
        _area(ref) {
            const u = this._cells.used(this._index);
            if (ref === undefined || ref === null) return u ? { r0: u[0], c0: u[1], r1: u[2], c1: u[3] } : null;
            const a = at(ref);
            if (a.r1 === P.MAX_ROW - 1) a.r1 = u ? Math.max(a.r0, u[2]) : a.r0;
            if (a.c1 === P.MAX_COL - 1) a.c1 = u ? Math.max(a.c0, u[3]) : a.c0;
            return a;
        }
        rows(ref) {
            this._book._calculated();
            const a = this._area(ref);
            return a ? this._cells.getRows(this._index, a.r0, a.c0, a.r1, a.c1) : [];
        }
        // The rows under a header as objects by its names.
        objects(ref) {
            const rows = this.rows(ref);
            if (!rows.length) return [];
            const seen = new Map();
            const keys = rows[0].map((v, i) => {
                const k = v === null ? colName((this._area(ref)).c0 + i) : String(v instanceof Date ? v.toISOString().slice(0, 10) : v);
                const n = (seen.get(k) || 0) + 1;
                seen.set(k, n);
                return n > 1 ? k + '_' + n : k;
            });
            const out = [];
            for (let r = 1; r < rows.length; r++) {
                const row = rows[r], o = {};
                let any = false;
                for (let c = 0; c < keys.length; c++) {
                    o[keys[c]] = row[c];
                    any = any || row[c] !== null;
                }
                if (any) out.push(o);
            }
            return out;
        }
        // Arrays, or objects under a header of their keys, from a cell on. Answers the range.
        setRows(ref, rows, options = {}) {
            const a = at(ref);
            if (!Array.isArray(rows)) rows = Array.from(rows);
            let list = rows;
            const objects = rows.length > 0 && isPlain(rows[0]);
            let columns = options.columns;
            if (objects) {
                if (!columns) {
                    const keys = new Set();
                    for (const o of rows) for (const k in o) keys.add(k);
                    columns = [...keys];
                }
                const keys = columns.map((c) => typeof c === 'string' ? c : c.key);
                list = rows.map((o) => keys.map((k) => o[k]));
            }
            const header = options.header !== undefined ? options.header : objects;
            if (header) {
                const names = Array.isArray(header) ? header : columns ? columns.map((c) => typeof c === 'string' ? c : c.name || c.key) : null;
                if (!names) throw new TypeError('setRows: rows of arrays need the header itself: { header: [names] }');
                list = [names.map((n) => typeof n === 'string' ? { text: n } : n), ...list];
            }
            this._book._sync();
            this._book._stale = true;
            const restyle = this._cells.setRows(this._index, a.r0, a.c0, list, options.formulas !== false);
            for (let i = 0; restyle && i < restyle.length; i += 2) this._dateFormat(restyle[i], restyle[i + 1]);
            let wide = 0;
            for (const r of list) if (r && r.length > wide) wide = r.length;
            if (!list.length || !wide) return null;
            const range = { r0: a.r0, c0: a.c0, r1: a.r0 + list.length - 1, c1: a.c0 + wide - 1 };
            if (header && options.headerStyle !== null) this.style(areaName({ ...range, r1: range.r0 }), options.headerStyle || { bold: true });
            return areaName(range);
        }
        // Rows after the last one used.
        append(rows, options) {
            const u = this._cells.used(this._index);
            return this.setRows(refName(u ? u[2] + 1 : 0, u ? u[1] : 0), rows, { header: false, ...options });
        }

        // ---- looks
        style(ref, style) {
            const s = P.checkStyle(style), a = at(ref), styles = this._book._styles, ids = new Map();
            const over = (id) => {
                if (!ids.has(id)) ids.set(id, styles.over(id, s));
                return ids.get(id);
            };
            if (a.r0 === 0 && a.r1 === P.MAX_ROW - 1) {  // whole columns
                for (let c = a.c0; c <= a.c1; c++) {
                    const col = this._cols.get(c) || {};
                    this._cols.set(c, { ...col, style: over(col.style || 0) });
                    this._cells.setColumnStyle(this._index, c, over(col.style || 0));
                }
                const u = this._cells.used(this._index);
                if (!u) return this;
                a.r1 = u[2];
                a.c1 = Math.min(a.c1, u[3]);
            } else if (a.c0 === 0 && a.c1 === P.MAX_COL - 1) {
                for (let r = a.r0; r <= a.r1; r++) this._cells.setRow(this._index, r, { style: over(this._cells.row(this._index, r).style) });
                const u = this._cells.used(this._index);
                if (!u) return this;
                a.r1 = Math.min(a.r1, u[2]);
                a.c1 = u[3];
            }
            // Runs of one format are written together.
            for (let r = a.r0; r <= a.r1; r++) {
                let from = a.c0, id = this._cells.style(this._index, r, from);
                for (let c = a.c0 + 1; c <= a.c1 + 1; c++) {
                    const next = c <= a.c1 ? this._cells.style(this._index, r, c) : -1;
                    if (next === id) continue;
                    this._cells.setStyle(this._index, r, from, r, c - 1, over(id));
                    from = c;
                    id = next;
                }
            }
            return this;
        }
        // { width, hidden, style, outline } of a column or several ('B', 'B:D', 2).
        column(ref, options) {
            const m = typeof ref === 'number' ? [colName(ref - 1), colName(ref - 1)] : String(ref).split(':');
            const a = needRef(m[0] + ':' + (m[1] || m[0]));
            if (options === undefined) {
                const c = this._cols.get(a.c0) || {};
                return { width: c.width === undefined ? null : c.width, hidden: !!c.hidden, outline: c.outline || 0 };
            }
            if (typeof options === 'number') options = { width: options };
            for (let c = a.c0; c <= a.c1; c++) {
                const now = { ...(this._cols.get(c) || {}) };
                if (options.width === null) delete now.width;
                else if (options.width !== undefined) now.width = Math.max(0, Math.min(255, options.width));
                if (options.hidden !== undefined) now.hidden = !!options.hidden;
                if (options.outline !== undefined) now.outline = options.outline;
                this._cols.set(c, now);
            }
            if (options.style) this.style(colName(a.c0) + ':' + colName(a.c1), options.style);
            return this;
        }
        row(n, options) {
            if (options === undefined) return this._cells.row(this._index, n - 1);
            const { style, ...rest } = typeof options === 'number' ? { height: options } : options;
            this._cells.setRow(this._index, n - 1, rest);
            if (style) this.style(n + ':' + n, style);
            return this;
        }
        // Widths that fit what the cells show.
        autoWidth(ref) {
            const a = this._area(ref);
            if (!a) return this;
            this._book._calculated();
            const styles = this._book._styles, last = Math.min(a.r1, a.r0 + 2000);
            for (let c = a.c0; c <= a.c1; c++) {
                let most = 0;
                for (let r = a.r0; r <= last; r++) {
                    const s = styles.get(this._cells.style(this._index, r, c));
                    const text = this._cells.text(this._index, r, c, s.format || '');
                    if (text) for (const line of text.split('\n')) most = Math.max(most, line.length * (s.bold ? 1.1 : 1) * ((s.size || styles.base.size) / styles.base.size));
                }
                if (most) this._cols.set(c, { ...(this._cols.get(c) || {}), width: Math.min(80, Math.max(6, most + 2)) });
            }
            return this;
        }
        merge(ref) {
            const a = at(ref);
            if (a.r0 === a.r1 && a.c0 === a.c1) throw new TypeError('merge: a range of more than one cell is needed');
            for (const m of this._merges)
                if (a.r0 <= m.r1 && m.r0 <= a.r1 && a.c0 <= m.c1 && m.c0 <= a.c1) throw new Error("merge: '" + areaName(a) + "' overlaps '" + areaName(m) + "'");
            this._merges.push(a);
            return this;
        }
        unmerge(ref) {
            const name = areaName(at(ref));
            this._merges = this._merges.filter((m) => areaName(m) !== name);
            return this;
        }
        get merges() { return this._merges.map(areaName); }
        // The rows and columns before a cell stay in view; null lets them go.
        freeze(ref) {
            const a = ref === null ? null : isPlain(ref) ? { r0: ref.rows || 0, c0: ref.columns || 0 } : at(ref);
            this._frozen = a && (a.r0 || a.c0) ? { r: a.r0, c: a.c0 } : null;
            return this;
        }
        get frozen() { return this._frozen ? refName(this._frozen.r, this._frozen.c) : null; }
        get gridLines() { return this._view.showGridLines !== '0'; }
        set gridLines(on) { this._view.showGridLines = on ? undefined : '0'; }
        get zoom() { return Number(this._view.zoomScale || 100); }
        set zoom(v) { this._view.zoomScale = Math.max(10, Math.min(400, Math.round(v))); }
        filter(ref) {
            this._filter = ref === null ? null : areaName(this._area(ref) || at('A1'));
            return this;
        }
        link(ref, url) {
            const a = at(ref), name = refName(a.r0, a.c0);
            this._tips.delete(name);
            if (!url) {
                this._links.delete(name);
                return this;
            }
            this._links.set(name, String(url));
            if (this._cells.get(this._index, a.r0, a.c0) === null) this._put(a.r0, a.c0, { text: String(url) }, false);
            return this.style(name, { color: '#0563C1', underline: true });
        }

        // ---- tables and pictures; what charts are made of (js/office_sheet_charts.js)
        // A range with a header as an Excel table. Totals: { Column: 'sum' }, in a row put below it.
        table(ref, options = {}) {
            const a = at(ref), index = this._index;
            if (a.r1 === a.r0) throw new TypeError('table: a header and at least one row are needed');
            for (const t of this._tables)
                if (a.r0 <= t.area.r1 && t.area.r0 <= a.r1 && a.c0 <= t.area.c1 && t.area.c0 <= a.c1) throw new Error("table: '" + areaName(a) + "' overlaps table '" + t.name + "'");
            const name = options.name || this._book._freeTableName();
            if (!/^[A-Za-z_\\\u0080-\uffff][\w.\\\u0080-\uffff]*$/.test(name) || parseRef(name) || /^[rc]$/i.test(name) || this._book._hasName(name))
                throw new TypeError("table: '" + name + "' is taken, or cannot be a table's name");
            const seen = new Set(), columns = [];
            for (let c = a.c0; c <= a.c1; c++) {
                const v = this._cells.get(index, a.r0, c);
                let title = v === null ? 'Column' + (c - a.c0 + 1) : typeof v === 'string' ? v : this.cell(a.r0 + 1, c + 1).text;
                const base = title;
                for (let k = 2; seen.has(title.toLowerCase()); k++) title = base + k;
                seen.add(title.toLowerCase());
                // The header's cell has to say exactly this.
                if (v !== title) this._put(a.r0, c, { text: title }, false);
                columns.push({ name: title });
            }
            const table = { name, area: a, header: true, totals: false, filter: options.filter !== false, style: options.style === null ? null : options.style || 'TableStyleMedium2', banded: options.banded !== false, columns };
            if (options.totals) {
                table.totals = true;
                a.r1++;
                let labelled = false;
                columns.forEach((col, i) => {
                    const how = options.totals[col.name];
                    if (!how) return;
                    if (!(how in P.TOTALS)) throw new TypeError("table: a total is " + Object.keys(P.TOTALS).join(', ') + "; not '" + how + "'");
                    col.total = how;
                    this._put(a.r1, a.c0 + i, { formula: 'SUBTOTAL(' + P.TOTALS[how] + ',' + name + '[' + col.name.replace(/(['#@[\]])/g, "'$1") + '])' }, true);
                    const like = this._cells.style(index, a.r1 - 1, a.c0 + i);
                    if (like) this._cells.setStyle(index, a.r1, a.c0 + i, a.r1, a.c0 + i, like);
                    labelled = labelled || i === 0;
                });
                if (!labelled) {
                    columns[0].label = 'Total';
                    this._put(a.r1, a.c0, { text: 'Total' }, false);
                }
                for (const k in options.totals) if (!columns.some((c) => c.name === k)) throw new TypeError("table: there is no column '" + k + "'");
            }
            this._tables.push(table);
            this._book._tablesChanged();
            return this;
        }
        get tables() {
            return this._tables.map((t) => ({ name: t.name, range: areaName(t.area), columns: t.columns.map((c) => c.name), totals: t.totals, style: t.style }));
        }
        // 'B2:B9' of this sheet or "Other!B2:B9".
        _chartRange(ref) {
            const m = /^(?:(?:'((?:[^']|'')+)'|([^'!]+))!)?([^!]+)$/.exec(String(ref));
            const name = m && (m[1] ? m[1].replace(/''/g, "'") : m[2]);
            const sheet = name ? this._book.sheet(name) : this;
            return { sheet, area: sheet._area(m ? m[3] : ref) };
        }
        _chartCells(sheet, area) {
            const index = sheet._index, cells = [];
            const style = sheet._book._styles.get(sheet._cells.style(index, area.r1, area.c1));
            for (const row of sheet._cells.getRows(index, area.r0, area.c0, area.r1, area.c1))
                for (const v of row) cells.push(v instanceof Date || isPlain(v) ? null : typeof v === 'boolean' ? Number(v) : v);
            // A date is its number, shown by its format.
            let i = 0;
            for (let r = area.r0; r <= area.r1; r++) for (let c = area.c0; c <= area.c1; c++, i++) if (cells[i] === null) cells[i] = sheet._cells.raw(index, r, c);
            return { ref: P.quoteSheet(sheet.name) + '!' + P.absolute(area), cells, format: style.format };
        }
        _chartSeries(o) {
            // A block: names across its first row, categories down its first column.
            const { sheet, area: a } = this._chartRange(o.data), index = sheet._index, out = [];
            const named = [];
            for (let c = a.c0; c <= a.c1; c++) named.push(sheet._cells.get(index, a.r0, c));
            const header = a.r1 > a.r0 && named.slice(1).concat(a.c0 === a.c1 ? named : []).some((v) => typeof v === 'string');
            const first = a.r0 + (header ? 1 : 0), labels = a.c1 > a.c0;
            const categories = labels ? this._chartCells(sheet, { r0: first, r1: a.r1, c0: a.c0, c1: a.c0 }) : null;
            for (let c = a.c0 + (labels ? 1 : 0); c <= a.c1; c++) {
                out.push({
                    nameRef: header ? this._chartCells(sheet, { r0: a.r0, r1: a.r0, c0: c, c1: c }) : null,
                    name: header ? undefined : 'Series ' + (out.length + 1), color: o.colors ? o.colors[out.length % o.colors.length] : undefined,
                    values: this._chartCells(sheet, { r0: first, r1: a.r1, c0: c, c1: c }), categories,
                });
            }
            return out;
        }
        // A picture: bytes, a path or a data: URL, its corner at a cell.
        image(ref, data, options = {}) {
            const probe = new Package.Writer().image('xl/', data, 'image');
            const ratio = probe.height / probe.width;
            const width = options.width || (options.height ? options.height / ratio : probe.width);
            this._images.push({ at: areaName(at(ref)), data, width, height: options.height || width * ratio, alt: options.alt });
            return this;
        }
        // The pictures: [{ at, data }].
        get images() {
            const file = this._book._file, part = this._part && file.related(this._part, 'drawing'), old = part ? P.drawnPictures(file, part) : [];
            return [...old.map((i) => ({ at: i.at, data: file.bytes(i.part) })), ...this._images.map((i) => ({ at: i.at, data: office.imageBytes(i.data) }))];
        }

        // How a cell's value came to be: { at, formula, value, note, steps: [{ text, at, formula, value, note, steps }] }.
        explain(ref) {
            const a = at(ref);
            this._book.calculate();
            return this._cells.explain(this._index, a.r0, a.c0);
        }

        // ---- other forms
        toTable(ref, options = {}) {
            this._book._calculated();
            const a = this._area(ref);
            if (!a) throw new Error("sheet '" + this._name + "' is empty");
            return this._cells.toTable(this._index, a.r0, a.c0, a.r1, a.c1, options.header !== false);
        }
        // `dates` names the columns that are milliseconds since 1970.
        fromTable(ref, table, options = {}) {
            const a = at(ref), header = options.header !== false;
            this._book._sync();
            this._book._stale = true;
            const n = this._cells.fromTable(this._index, a.r0, a.c0, table, header, options.dates || []);
            const wide = this._cells.used(this._index);
            if (header && wide) this.style(areaName({ r0: a.r0, c0: a.c0, r1: a.r0, c1: wide[3] }), { bold: true });
            return n;
        }
        toCSV(options = {}) {
            this._book._calculated();
            const a = this._area(options.range);
            return a ? this._cells.csvOut(this._index, a.r0, a.c0, a.r1, a.c1, options) : '';
        }

        // ---- the part
        _read(reader, part) {
            this._part = part;
            const source = new P.Source(this._cells.readSheet(this._index, reader.bytes(part))), { root } = source;
            this._declared = source.declared;
            this._ext = source.extensions();
            const rels = new Map(reader.rels(part).map((r) => [r.id, r]));
            for (const n of kids(root)) {
                if (KEPT.includes(n.name)) this._kept.set(n.name, serialize(n));
                if (TAKEN.includes(n.name)) this._kept.set(n.name, source.take(n));
                if (n.name === 'mc:AlternateContent') {  // controls and embedded objects are often in one
                    const xml = source.take(n), what = /<(?:[\w.-]+:)?(controls|oleObjects)[\s>]/.exec(xml);
                    if (what) this._kept.set(what[1], xml);
                } else if (n.name === 'cols') {
                    for (const c of kids(n, 'col')) {
                        const a = c.attrs, col = {};
                        if (a.width !== undefined) col.width = Number(a.width);
                        if (a.hidden === '1' || a.hidden === 'true') col.hidden = true;
                        if (a.style && a.style !== '0') col.style = Number(a.style);
                        if (a.outlineLevel) col.outline = Number(a.outlineLevel);
                        const more = P.others(c, 'min', 'max', 'width', 'hidden', 'style', 'outlineLevel', 'customWidth');
                        if (Object.keys(more).length) col.more = more;
                        for (let i = Number(a.min) - 1; i < Math.min(Number(a.max), P.MAX_COL); i++) {
                            this._cols.set(i, col);
                            if (col.style) this._cells.setColumnStyle(this._index, i, col.style);
                        }
                    }
                } else if (n.name === 'mergeCells') {
                    this._merges = kids(n, 'mergeCell').map((m) => parseRef(m.attrs.ref)).filter((m) => m);
                } else if (n.name === 'sheetViews') {
                    const v = kid(n, 'sheetView');
                    if (!v) continue;
                    this._view = { ...v.attrs };
                    for (const k in this._view) if (k === 'workbookViewId' || k === 'tabSelected' || k.includes(':')) delete this._view[k];
                    const p = kid(v, 'pane');
                    if (p && /^frozen/.test(p.attrs.state || '')) this._frozen = { r: Number(p.attrs.ySplit || 0), c: Number(p.attrs.xSplit || 0) };
                    this._panes = { frozen: JSON.stringify(this._frozen), xml: kids(v).map((x) => source.take(x)).join('') };
                    this._views = kids(n, 'sheetView').slice(1).map((x) => source.take(x));
                } else if (n.name === 'autoFilter') {
                    this._filter = { xml: serialize(n) };
                } else if (n.name === 'conditionalFormatting') {
                    this._rules.push(source.take(n));
                } else if (n.name === 'dataValidations') {
                    for (const d of kids(n, 'dataValidation')) this._validations.push(source.take(d));
                } else if (n.name === 'hyperlinks') {
                    for (const h of kids(n, 'hyperlink')) {
                        const r = h.attrs['r:id'] ? rels.get(h.attrs['r:id']) : null, a = parseRef(h.attrs.ref);
                        const to = (r ? r.target : '') + (h.attrs.location ? '#' + h.attrs.location : '');
                        if (!a || !to) continue;
                        const { display, tooltip } = h.attrs, name = refName(a.r0, a.c0);
                        this._links.set(name, to);
                        if (display !== undefined || tooltip !== undefined || areaName(a) !== name) this._tips.set(name, { area: a, display, tooltip });
                    }
                } else if (n.name === 'tableParts') {
                    for (const t of kids(n, 'tablePart')) {
                        const r = rels.get(t.attrs['r:id']);
                        const table = r && reader.has(r.target) && P.readTable(reader, r.target);
                        if (table) this._tables.push(table);
                    }
                }
            }
        }
        _write(pkg, part, index) {
            const out = new Map(this._kept), book = this._book;
            const reader = book._file;
            pkg.add(part, '', TYPE + 'worksheet+xml');
            let drawing = null;
            if (this._part) {
                for (const r of reader.rels(this._part)) {
                    // Tables and links are written again below.
                    if (r.type === 'table' || r.type === 'hyperlink' || (!r.external && !reader.has(r.target))) continue;
                    pkg.follow(reader, part, r, (x) => x.type === 'worksheet');
                    if (r.type === 'drawing') drawing = r.target;
                }
            }
            const ids = new Set((pkg.relations.get(part) || []).map((r) => r.id)), extensions = this._ext.filter((x) => P.extLinked(x, ids));
            // The settings of a printer can go; what is nothing without its part goes with it.
            if (out.has('pageSetup') && !P.extLinked(out.get('pageSetup'), ids)) out.set('pageSetup', out.get('pageSetup').replace(/\sr:id="[^"]*"/, ''));
            for (const [k, xml] of [...out]) if (!xml || !P.extLinked(xml, ids)) out.delete(k);
            if (extensions.length) out.set('extLst', el('extLst', {}, extensions));
            if (drawing && this._redrawn) this._redrawn(pkg, drawing);
            if (this._charts.length || this._images.length) drawing = this._writeDrawing(pkg, part, drawing);
            if (drawing) out.set('drawing', el('drawing', { 'r:id': pkg.relate(part, 'drawing', drawing) }));
            const u = this._cells.used(index);
            out.set('dimension', el('dimension', { ref: u ? areaName({ r0: u[0], c0: u[1], r1: u[2], c1: u[3] }) : 'A1' }));
            const f = this._frozen, corner = f && refName(f.r, f.c), pane = f && (f.r && f.c ? 'bottomRight' : f.r ? 'bottomLeft' : 'topRight');
            const old = this._panes, same = old && old.frozen === JSON.stringify(f) && P.extLinked(old.xml, ids);
            out.set('sheetViews', el('sheetViews', {}, [el('sheetView', { ...this._view, tabSelected: book._front() === this ? 1 : undefined, workbookViewId: 0 },
                same ? old.xml : f && el('pane', { xSplit: f.c || undefined, ySplit: f.r || undefined, topLeftCell: corner, activePane: pane, state: 'frozen' }) + el('selection', { pane })), ...this._views.slice(0, Math.max(0, book._windows - 1))]));
            if (!out.has('sheetFormatPr')) out.set('sheetFormatPr', '<sheetFormatPr defaultRowHeight="15"/>');
            if (!out.has('pageMargins')) out.set('pageMargins', '<pageMargins left="0.7" right="0.7" top="0.75" bottom="0.75" header="0.3" footer="0.3"/>');
            const cols = [...this._cols.entries()].filter(([, c]) => c.width !== undefined || c.hidden || c.style || c.outline || c.more).sort((a, b) => a[0] - b[0]);
            const runs = [];
            for (const [i, c] of cols) {
                const last = runs[runs.length - 1], key = JSON.stringify([c.width, !!c.hidden, c.style || 0, c.outline || 0, c.more || 0]);
                if (last && last.key === key && last.max === i) last.max = i + 1;
                else runs.push({ key, c, min: i + 1, max: i + 1 });
            }
            if (runs.length) {
                out.set('cols', el('cols', {}, runs.map((r) => el('col', {
                    ...r.c.more, min: r.min, max: r.max, width: r.c.width === undefined ? 9.140625 : r.c.width, style: r.c.style || undefined, hidden: r.c.hidden, customWidth: r.c.width !== undefined, outlineLevel: r.c.outline || undefined,
                }))));
            }
            if (this._filter) out.set('autoFilter', this._filter.xml || el('autoFilter', { ref: this._filter }));
            if (this._merges.length) out.set('mergeCells', el('mergeCells', { count: this._merges.length }, this._merges.map((m) => el('mergeCell', { ref: areaName(m) }))));
            if (this._rules.length) out.set('conditionalFormatting', this._rules.join(''));
            if (this._validations.length) out.set('dataValidations', el('dataValidations', { count: this._validations.length }, this._validations));
            if (this._links.size) {
                out.set('hyperlinks', el('hyperlinks', {}, [...this._links].map(([ref, to]) => {
                    const hash = to.indexOf('#'), { area, ...more } = this._tips.get(ref) || {}, on = area ? areaName(area) : ref;
                    if (hash === 0) return el('hyperlink', { ref: on, location: to.slice(1), ...more });
                    return el('hyperlink', { ref: on, 'r:id': pkg.relate(part, 'hyperlink', hash > 0 ? to.slice(0, hash) : to, { external: true }), location: hash > 0 ? to.slice(hash + 1) : undefined, ...more });
                })));
            }
            if (this._tables.length) {
                out.set('tableParts', el('tableParts', { count: this._tables.length }, this._tables.map((t) => {
                    // Under its own name; a copy of it gets another.
                    const p = t.part && !pkg.has(t.part) ? t.part : pkg.free('xl/tables/table', '.xml');
                    pkg.add(p, P.writeTable(t, t.id || ++book._tableId), TYPE + 'table+xml');
                    if (t.part) for (const r of reader.rels(t.part)) pkg.follow(reader, p, r);  // the query it is filled by
                    return el('tablePart', { 'r:id': pkg.relate(part, 'table', p) });
                })));
            }
            const i = ORDER.indexOf('sheetData');
            const join = (names) => names.map((n) => out.get(n) || '').join('');
            const open = HEAD + '<worksheet xmlns="' + NS.s + '" xmlns:r="' + NS.r + '"' + this._declared + '>';
            pkg.parts.get(part).data = this._cells.sheetPart(index, open + join(ORDER.slice(0, i)), join(ORDER.slice(i + 1)) + '</worksheet>');
        }
        _writeDrawing(pkg, sheetPart, old) {
            const part = old || pkg.free('xl/drawings/drawing', '.xml');
            const had = old ? new globalThis.TextDecoder().decode(pkg.parts.get(old).data) : HEAD + el('xdr:wsDr', xmlns('xdr', 'a', 'r'), ' ');
            if (!old) pkg.add(part, '', 'application/vnd.openxmlformats-officedocument.drawing+xml');
            let id = 1000, frames = '';
            for (const o of this._charts) {
                const p = pkg.free('xl/charts/chart', '.xml');
                pkg.add(p, P.chartPart(o, this._chartSeries(o)), 'application/vnd.openxmlformats-officedocument.drawingml.chart+xml');
                id++;
                frames += P.anchor(needRef(o.at), o.width, o.height, P.chartFrame(id, 'Chart ' + (id - 1000), pkg.relate(part, 'chart', p)), o.dx, o.dy);
            }
            for (const i of this._images) {
                const m = pkg.image('xl/', i.data, 'image');
                id++;
                frames += P.anchor(needRef(i.at), i.width, i.height, P.pictureFrame(id, 'Picture ' + (id - 1000), i.alt, pkg.relate(part, 'image', m.part), i.width, i.height), i.dx, i.dy);
            }
            // In an old drawing the namespaces may go by other prefixes, or not be declared.
            if (old) frames = frames.replace(/<xdr:oneCellAnchor>/g, '<xdr:oneCellAnchor xmlns:xdr="' + NS.xdr + '" xmlns:a="' + NS.a + '" xmlns:r="' + NS.r + '">');
            const end = had.lastIndexOf('</');
            pkg.parts.get(part).data = end > 0 ? had.slice(0, end) + frames + had.slice(end) : had.replace(/\/>\s*$/, '>' + frames + '</' + /<([\w:]+)[^<]*\/>\s*$/.exec(had)[1] + '>');
            return part;
        }
    }

    class Workbook {
        constructor(options = {}) {
            this._cells = office.createBook();
            this._styles = P.Styles.fresh();
            this._file = null;
            this._stale = false;
            this._tableId = 0;
            this.sheets = [];
            this.date1904 = !!options.date1904;
            this.properties = {};
            this.iterate = options.iterate === true ? {} : options.iterate || null;
            this.active = null;
            this._others = [];   // the file's sheets that are only a chart or a dialog: { name, state, id, type, part, after }
            this._shown = null;  // of those, the one in front, as long as `active` stays { other, active }
            this._windows = 1;
            this._notes = [];    // what the file says of its names: { name, on, attrs }
        }
        // The sheet the file opens at.
        _front() { return this._shown && this._shown.active === this.active ? this._shown.other : this.active; }
        // All sheets in their order, those with no cells too.
        _order() {
            const after = (s) => this._others.filter((o) => o.after === s);
            return [...after(null), ...this.sheets.flatMap((s) => [s, ...after(s)]), ...this._others.filter((o) => o.after && !this.sheets.includes(o.after))];
        }
        // The kinds of the formats, so cells know which numbers are dates.
        _sync() {
            if (!this._styles.dirty && this._dates) return;
            const date = this._styles.add({ format: 'yyyy-mm-dd' }), time = this._styles.add({ format: 'yyyy-mm-dd hh:mm' });
            this._cells.setDateStyles(this._styles.dateKinds(), date, time, this.date1904);
            this._dates = true;
            this._styles.dirty = false;
        }
        _calculated() {
            this._sync();
            if (this._stale) this.calculate();
        }
        _checkName(name, self) {
            const n = String(name);
            if (!n || n.length > 31 || /[\\/?*[\]:]/.test(n) || n.startsWith("'") || n.endsWith("'") || /^history$/i.test(n))
                throw new TypeError("'" + n + "' cannot be a sheet's name: 1 to 31 characters, none of \\ / ? * [ ] :");
            if ([...this.sheets, ...this._others].some((s) => s !== self && s.name.toLowerCase() === n.toLowerCase())) throw new Error("there already is a sheet '" + n + "'");
            return n;
        }
        _hasName(name) {
            const n = name.toLowerCase();
            return this.sheets.some((s) => s._tables.some((t) => t.name.toLowerCase() === n)) || this._cells.getNames().some((d) => d.name.toLowerCase() === n);
        }
        _freeTableName() {
            for (let i = 1; ; i++) if (!this._hasName('Table' + i)) return 'Table' + i;
        }
        _tablesChanged() {
            this._cells.setTables(this.sheets.flatMap((s, i) => s._tables.map((t) => ({ name: t.name, sheet: i, ref: areaName(t.area), header: t.header, totals: t.totals, columns: t.columns.map((c) => c.name) }))));
            this._stale = true;
        }
        // By name, or by place from 0.
        sheet(which = 0) {
            const s = typeof which === 'number' ? this.sheets[which] : this.sheets.find((x) => x.name.toLowerCase() === String(which).toLowerCase());
            if (!s) throw new Error("there is no sheet '" + which + "'; there are " + this.sheets.map((x) => "'" + x.name + "'").join(', '));
            return s;
        }
        has(name) { return this.sheets.some((s) => s.name.toLowerCase() === String(name).toLowerCase()); }
        // A new sheet, with rows (as setRows takes them) or without.
        add(name, rows, options) {
            let n = name;
            for (let i = this.sheets.length + 1; n === undefined; i++) if (!this.has('Sheet' + i) && !this._others.some((o) => o.name === 'Sheet' + i)) n = 'Sheet' + i;
            const s = new Sheet(this, this._checkName(n));
            this._cells.addSheet(s._name);
            this.sheets.push(s);
            if (!this.active) this.active = s;
            if (rows) s.setRows('A1', rows, options);
            return s;
        }
        remove(which) {
            const s = which instanceof Sheet ? which : this.sheet(which), i = s._index;
            if (this.sheets.length === 1) throw new Error('a workbook keeps at least one sheet');
            this._cells.removeSheet(i);
            this.sheets.splice(i, 1);
            if (this.active === s) this.active = this.sheets[Math.min(i, this.sheets.length - 1)];
            this._tablesChanged();
            return this;
        }
        // define('TaxRate', 'Sheet1!$B$1'), and null to forget it.
        define(name, formula) {
            const names = this._cells.getNames().filter((d) => d.name.toLowerCase() !== String(name).toLowerCase() || d.sheet >= 0);
            if (formula !== null) {
                if (!/^[A-Za-z_\\\u0080-\uffff][\w.\\\u0080-\uffff]*$/.test(name) || parseRef(name) || /^[rc]$/i.test(name)) throw new TypeError("'" + name + "' cannot be a name");
                names.push({ name, text: String(formula).replace(/^=/, ''), sheet: -1 });
            }
            this._cells.setNames(names);
            this._stale = true;
            return this;
        }
        get names() {
            const out = {};
            for (const d of this._cells.getNames()) if (!d.name.startsWith('_xlnm.')) out[d.name] = d.text;
            return out;
        }
        // Works out the formulas a change reaches, or all of them with { all: true }:
        // { formulas, worked, errors, unsupported, kept, circular }. book.iterate, as
        // { iterations, change }, has circles worked out again and again.
        calculate(options = {}) {
            this._sync();
            const now = new Date(), i = this.iterate;
            this._stale = false;
            return this._cells.calc(now.getTime() - now.getTimezoneOffset() * 60000, { all: !!options.all, iterate: !!i, iterations: i ? i.iterations : undefined, change: i ? i.change : undefined });
        }
        // What looks like a mistake: [{ kind, sheet, range, message }].
        check() {
            this.calculate();
            return this._cells.check();
        }

        static read(source) {
            const reader = new Package.Reader(source, 'bro.sheet.open');
            const main = reader.main('bro.sheet.open');
            const root = reader.xml(main);
            if (root.name !== 'workbook') throw new Error('bro.sheet.open: this is not a spreadsheet' + (reader.type(main).includes('sheet.binary') ? ' but an xlsb, which is not read' : ''));
            const book = new Workbook();
            book._file = reader;
            const pr = kid(root, 'workbookPr');
            book.date1904 = !!pr && (pr.attrs.date1904 === '1' || pr.attrs.date1904 === 'true');
            book.properties = office.readProperties(reader);
            const how = kid(root, 'calcPr');
            if (how && /^(1|true)$/.test(how.attrs.iterate || '')) book.iterate = { iterations: Number(how.attrs.iterateCount || 100), change: Number(how.attrs.iterateDelta || 0.001) };
            const styles = reader.related(main, 'styles'), strings = reader.related(main, 'sharedStrings');
            if (styles) book._styles = P.Styles.read(reader.bytes(styles));
            book._sync();
            if (strings) book._cells.readSharedStrings(reader.bytes(strings));
            const rels = new Map(reader.rels(main).map((r) => [r.id, r]));
            const places = [], fronts = [];
            for (const s of kids(kid(root, 'sheets'), 'sheet')) {
                const r = rels.get(s.attrs['r:id']);
                places.push(r && r.type === 'worksheet' && reader.has(r.target) ? book.sheets.length : -1);
                if (places[places.length - 1] < 0) {
                    if (!r || (r.type !== 'chartsheet' && r.type !== 'dialogsheet') || !reader.has(r.target)) continue;
                    fronts[places.length - 1] = { name: s.attrs.name, state: s.attrs.state || 'visible', id: Number(s.attrs.sheetId) || 0, type: r.fullType, part: r.target, after: book.sheets[book.sheets.length - 1] || null };
                    book._others.push(fronts[places.length - 1]);
                    continue;
                }
                const sheet = new Sheet(book, s.attrs.name);
                sheet.state = s.attrs.state || 'visible';
                sheet._id = Number(s.attrs.sheetId) || 0;
                book._cells.addSheet(sheet._name);
                book.sheets.push(sheet);
                sheet._read(reader, r.target);
            }
            if (!book.sheets.length) throw new Error('bro.sheet.open: the workbook has no sheets');
            const views = kids(kid(root, 'bookViews'), 'workbookView'), tab = Number(views[0] && views[0].attrs.activeTab || 0);
            book._windows = Math.max(1, views.length);
            book.active = book.sheets[places[tab]] || book.sheets[0];
            if (fronts[tab]) book._shown = { other: fronts[tab], active: book.active };
            const names = [];
            for (const d of kids(kid(root, 'definedNames'), 'definedName')) {
                const on = d.attrs.localSheetId === undefined ? -1 : places[Number(d.attrs.localSheetId)];
                if (d.attrs.localSheetId !== undefined && !(on >= 0)) continue;
                names.push({ name: d.attrs.name, text: office.formulaFromFile(textOf(d)), sheet: on });
                const attrs = P.others(d, 'name', 'localSheetId');
                if (Object.keys(attrs).length) book._notes.push({ name: d.attrs.name, on: on < 0 ? null : book.sheets[on], attrs });
            }
            // Formulas name another workbook by its place among these: [1]Rates!A1.
            book._cells.setLinks(kids(kid(root, 'externalReferences'), 'externalReference').length);
            book._cells.setNames(names);
            book._tablesChanged();
            book._stale = false;  // the file's own values are shown until something changes
            return book;
        }
        toBytes(options = {}) {
            if (!this.sheets.length) this.add();
            this._calculated();
            if (!this.sheets.some((s) => s.state === 'visible')) throw new Error('at least one sheet has to be visible');
            const pkg = new Package.Writer(), file = this._file;
            const main = 'xl/workbook.xml';
            pkg.taken = file;
            let macros = false;
            pkg.relate('', 'officeDocument', main);
            pkg.add(main, '', TYPE + 'sheet.main+xml');
            let caches = '', links = '', extensions = [], spills = 1, metadata = false, about = {}, how = {}, views = [{}];
            const kept = {};
            if (file) {
                const old = file.main('save'), source = new P.Source(file.bytes(old)), { root } = source;
                const used = new Set();
                let model = false;
                for (const r of file.rels(old)) {
                    if (r.external || !file.has(r.target)) continue;
                    if (!CARRIED.test(r.type) && !(r.type === 'vbaProject' && options.macros)) continue;
                    pkg.copy(file, r.target, (x) => x.type === 'worksheet');
                    used.add(pkg.relate(main, r.fullType, r.target, { id: r.id }));
                    macros = macros || r.type === 'vbaProject';
                    model = model || r.type === 'powerPivotData';
                    if (r.type === 'sheetMetadata') {
                        metadata = true;
                        spills = P.spillMetadata(file.xml(r.target));
                    }
                }
                caches = kids(kid(root, 'pivotCaches'), 'pivotCache').filter((c) => used.has(c.attrs['r:id']))
                    .map((c) => el('pivotCache', { cacheId: c.attrs.cacheId, 'r:id': c.attrs['r:id'] })).join('');
                links = kids(kid(root, 'externalReferences'), 'externalReference').filter((x) => used.has(x.attrs['r:id'])).map((x) => el('externalReference', { 'r:id': x.attrs['r:id'] })).join('');
                extensions = source.extensions().filter((x) => P.extLinked(x, used) && (model || !x.includes(DATA_MODEL)));
                about = P.others(kid(root, 'workbookPr'), 'date1904');
                how = P.others(kid(root, 'calcPr'), 'calcId', 'iterate', 'iterateCount', 'iterateDelta', 'fullCalcOnLoad', 'calcCompleted');
                if (kid(kid(root, 'bookViews'), 'workbookView')) views = kids(kid(root, 'bookViews'), 'workbookView').map((v) => P.others(v));
                for (const n of kids(root)) if (BOOK_TAKEN.includes(n.name)) kept[n.name] = (kept[n.name] || '') + source.take(n);
            }
            if (![...pkg.parts.keys()].some((k) => k.startsWith('xl/theme/'))) {
                pkg.add('xl/theme/theme1.xml', office.theme({ major: 'Calibri Light', minor: 'Calibri' }), 'application/vnd.openxmlformats-officedocument.theme+xml');
                pkg.relate(main, 'theme', 'xl/theme/theme1.xml');
            }
            if (macros) pkg.parts.get(main).type = 'application/vnd.ms-excel.sheet.macroEnabled.main+xml';
            this._tableId = Math.max(0, ...this.sheets.flatMap((s) => s._tables.map((t) => t.id || 0)));
            this._cells.beginWrite(spills);
            const order = this._order(), front = this._front();
            let lastId = Math.max(0, ...this.sheets.map((s) => s._id), ...this._others.map((o) => o.id));
            const list = order.map((s) => {
                if (!(s instanceof Sheet)) {
                    pkg.copy(file, s.part, (x) => x.type === 'worksheet');
                    // Two sheets selected would be edited together.
                    if (s !== front) pkg.parts.get(s.part).data = new globalThis.TextDecoder().decode(file.bytes(s.part)).replace(/(<(?:\w+:)?sheetView\b[^>]*?)\stabSelected="[^"]*"/g, '$1');
                    return el('sheet', { name: s.name, sheetId: s.id || ++lastId, state: s.state === 'visible' ? undefined : s.state, 'r:id': pkg.relate(main, s.type, s.part) });
                }
                const i = this.sheets.indexOf(s), part = 'xl/worksheets/sheet' + (i + 1) + '.xml';
                s._write(pkg, part, i);
                return el('sheet', { name: s.name, sheetId: s._id || ++lastId, state: s.state === 'visible' ? undefined : s.state, 'r:id': pkg.relate(main, 'worksheet', part) });
            });
            if (this._cells.spilled() && !metadata) pkg.relate(main, 'sheetMetadata', pkg.add('xl/metadata.xml', P.SPILLS, TYPE + 'sheetMetadata+xml'));
            const strings = this._cells.sharedStringsPart();
            if (strings) pkg.relate(main, 'sharedStrings', pkg.add('xl/sharedStrings.xml', strings, TYPE + 'sharedStrings+xml'));
            pkg.relate(main, 'styles', pkg.add('xl/styles.xml', this._styles.write(), TYPE + 'styles+xml'));
            if (this._moveParts) this._moveParts(pkg);
            if (this._writePivots) caches += this._writePivots(pkg, main, caches);
            const names = this._cells.getNames().filter((d) => this._cells.formulaFits(d.text) && d.name !== '_xlnm._FilterDatabase');
            this.sheets.forEach((s, i) => {  // Excel's own note of where a filter is
                const ref = s._filter && (s._filter.xml ? (/ref="([^"]+)"/.exec(s._filter.xml) || [])[1] : s._filter);
                if (ref && parseRef(ref)) names.push({ name: '_xlnm._FilterDatabase', text: P.quoteSheet(s.name) + '!' + P.absolute(needRef(ref)), sheet: i, hidden: true });
            });
            const tab = Math.max(0, order.indexOf(front)), within = (n) => n === undefined ? undefined : Math.min(Number(n), order.length - 1);
            const noted = (d) => (this._notes.find((n) => n.name === d.name && (n.on ? this.sheets.indexOf(n.on) : -1) === d.sheet) || {}).attrs;
            pkg.parts.get(main).data = HEAD + el('workbook', { xmlns: NS.s, 'xmlns:r': NS.r }, [
                kept.fileSharing, el('workbookPr', { ...about, date1904: this.date1904 }), kept.workbookProtection,
                el('bookViews', {}, views.map((v, i) => el('workbookView', { ...v, firstSheet: within(v.firstSheet), activeTab: i ? within(v.activeTab) : tab }))),
                el('sheets', {}, list), kept.functionGroups, links && el('externalReferences', {}, links),
                names.length && el('definedNames', {}, names.map((d) => el('definedName', { ...noted(d), name: d.name, localSheetId: d.sheet >= 0 ? order.indexOf(this.sheets[d.sheet]) : undefined, ...(d.hidden ? { hidden: true } : {}) }, esc(office.formulaToFile(d.text))))),
                el('calcPr', { ...how, calcId: 191029, iterate: this.iterate ? 1 : undefined, iterateCount: this.iterate ? this.iterate.iterations : undefined, iterateDelta: this.iterate ? this.iterate.change : undefined, fullCalcOnLoad: 1 }), kept.oleSize, kept.customWorkbookViews,
                caches && el('pivotCaches', {}, caches), kept.webPublishing, kept.fileRecoveryPr, kept.webPublishObjects,
                extensions.length && el('extLst', {}, extensions),
            ]);
            pkg.properties(this.properties, 'Microsoft Excel', file);
            return pkg.bytes();
        }
        save(path) {
            if (typeof path !== 'string') throw new TypeError('save: a path is needed');
            if (/\.(csv|tsv)$/i.test(path)) return office.deliver(this.active.toCSV({ delimiter: /\.tsv$/i.test(path) ? '\t' : ',' }), path);
            return office.deliver(this.toBytes({ macros: /\.xlsm$/i.test(path) }), path);
        }
    }

    const csvBook = (text, options = {}) => {
        const book = new Workbook(options), sheet = book.add(options.name || 'Sheet1');
        book._sync();
        book._cells.csvIn(0, text, options);
        return sheet._book;
    };
    const open = (source, options = {}) => {
        if (typeof source === 'string' && /\.(csv|tsv|txt)$/i.test(source))
            return csvBook(office.readFile(source), { ...options, delimiter: options.delimiter || (/\.tsv$/i.test(source) ? '\t' : undefined) });
        return Workbook.read(source);
    };
    // Rows, or { sheet: rows }, straight to a workbook.
    const from = (data, options) => {
        const book = new Workbook(options);
        if (Array.isArray(data)) book.add(undefined, data, options);
        else for (const name in data) book.add(name, data[name], options);
        for (const s of book.sheets) {
            s.autoWidth();
            const first = book._cells.used(s._index) && s._cells.style(s._index, 0, 0);
            if (first && book._styles.get(first).bold) s.freeze('A2');
        }
        return book;
    };

    globalThis.bro.sheet = {
        open, from,
        create: (options) => new Workbook(options),
        csv: csvBook,
        // The first sheet's rows (or the one named) as objects, or arrays with { header: false }.
        read: (source, options = {}) => {
            const s = open(source, options).sheet(options.sheet === undefined ? 0 : options.sheet);
            return options.header === false ? s.rows(options.range) : s.objects(options.range);
        },
        write: (path, data, options) => from(data, options).save(path),
        format: (value, code) => office.format(value, code, false),
        columnName: (n) => colName(n - 1),
        columnNumber: (name) => colNumber(String(name)) + 1,
        Workbook, Sheet, Cell,
    };
})();
