// Pivot tables of bro.sheet's sheets (docs/sheet-data-api.js). One made here is
// worked out at once and written with its cache, so it shows in every program and
// Excel goes on with it; those of a file are read as the same description.

(function () {
    const office = globalThis.__bro_office;
    const P = office.sheetParts;
    const { NS, HEAD, esc, el, kids, kid, textOf } = office;
    const { Sheet, Workbook } = globalThis.bro.sheet;
    const { needRef, refName, areaName } = P;
    const TYPE = 'application/vnd.openxmlformats-officedocument.spreadsheetml.';

    const TOTALS = { sum: 'Sum', count: 'Count', average: 'Average', max: 'Max', min: 'Min', product: 'Product', countNums: 'Count', stdDev: 'StdDev', stdDevp: 'StdDevp', var: 'Var', varp: 'Varp' };
    const SHOWN = { percentOfTotal: 'percentOfTotal', percentOfRow: 'percentOfRow', percentOfColumn: 'percentOfCol' };

    // ---- the source ------------------------------------------------------------------------

    // The rows a pivot is made from: a range with a header ('Data!A1:D99') or a table's name.
    const source = (sheet, text) => {
        for (const s of sheet._book.sheets) {
            const t = s._tables.find((x) => x.name.toLowerCase() === text.toLowerCase());
            if (t) return { sheet: s, area: { ...t.area, r1: t.area.r1 - (t.totals ? 1 : 0) }, table: t.name };
        }
        return sheet._chartRange(text);
    };
    const keyOf = (v) => v === null || v === '' ? '' : v instanceof Date ? 'd' + v.getTime() : typeof v === 'object' ? 'e' + v.error : typeof v === 'string' ? 's' + v.toLowerCase() : typeof v + String(v);
    const rank = (v) => v === null || v === '' ? 4 : typeof v === 'boolean' ? 2 : typeof v === 'object' && !(v instanceof Date) ? 3 : typeof v === 'string' ? 1 : 0;
    const order = (a, b) => rank(a) - rank(b) || (typeof a === 'string' ? a.localeCompare(b) : Number(a) - Number(b));
    const label = (v) => v === null || v === '' ? '(blank)' : v instanceof Date ? v.toISOString().slice(0, 10) : typeof v === 'boolean' ? String(v).toUpperCase() : typeof v === 'object' ? v.error : v;

    class Pivot {
        constructor(sheet, ref, o) {
            const at = needRef(ref);
            Object.assign(this, { sheet, r: at.r0, c: at.c0, options: o, drawn: null });
            const many = (v) => v === undefined || v === null ? [] : Array.isArray(v) ? v : [v];
            this.rows = many(o.rows);
            this.columns = many(o.columns);
            this.filters = many(o.filters).map((f) => typeof f === 'string' ? { field: f } : f);
            this.values = many(o.values).map((v) => ({ as: 'sum', ...(typeof v === 'string' ? { field: v } : v) }));
            if (!this.rows.length || !this.values.length) throw new TypeError('pivot: rows and values are needed');
            for (const v of this.values) {
                if (!(v.as in TOTALS)) throw new TypeError('pivot: `as` is ' + Object.keys(TOTALS).join(', ') + "; not '" + v.as + "'");
                if (v.show !== undefined && !(v.show in SHOWN)) throw new TypeError('pivot: `show` is ' + Object.keys(SHOWN).join(', '));
            }
            const used = [...this.rows, ...this.columns, ...this.filters.map((f) => f.field)];
            if (new Set(used.map((x) => String(x).toLowerCase())).size !== used.length) throw new TypeError('pivot: a field is in rows, columns or filters once');
            this.name = o.name || sheet._book._freePivotName();
            this.read();
        }
        // Takes the source in: fields, and the different items of those that need them.
        read() {
            const s = source(this.sheet, this.options.source || this.options.data || '');
            if (!s.area || s.area.r1 <= s.area.r0) throw new Error('pivot: the source has no rows under its header');
            const all = s.sheet.rows(areaName(s.area));
            this.from = s;
            this.fields = all[0].map((v, i) => ({ name: v === null ? '' : String(label(v)), i }));
            const blank = this.fields.find((f) => !f.name);
            if (blank) throw new Error('pivot: column ' + P.colName(s.area.c0 + blank.i) + ' of the source has no header');
            this.records = all.slice(1);
            const find = (name) => {
                const f = this.fields.find((x) => x.name.toLowerCase() === String(name).toLowerCase());
                if (!f) throw new Error("pivot: the source has no column '" + name + "'; it has " + this.fields.map((x) => x.name).join(', '));
                return f;
            };
            this.rowFields = this.rows.map(find);
            this.columnFields = this.columns.map(find);
            this.pages = this.filters.map((f) => ({ field: find(f.field), value: f.value }));
            this.data = this.values.map((v) => {
                const field = find(v.field);
                let name = v.name || TOTALS[v.as] + ' of ' + field.name;
                if (this.fields.some((f) => f.name.toLowerCase() === name.toLowerCase())) name += ' ';  // Excel wants it unlike any column's
                return { ...v, field, name };
            });
            for (const f of [...this.rowFields, ...this.columnFields, ...this.pages.map((p) => p.field)]) {
                const seen = new Map();
                for (const r of this.records) if (!seen.has(keyOf(r[f.i]))) seen.set(keyOf(r[f.i]), r[f.i] === '' ? null : r[f.i]);
                f.items = [...seen.values()].sort(order);
                f.place = new Map(f.items.map((v, i) => [keyOf(v), i]));
            }
            for (const p of this.pages) {
                if (p.value === undefined) continue;
                p.item = p.field.place.get(keyOf(p.value));
                if (p.item === undefined) throw new Error("pivot: '" + p.field.name + "' has no item '" + label(p.value) + "'");
            }
        }

        // ---- the numbers
        total(records, v) {
            const cells = records.map((r) => r[v.field.i]).filter((x) => x !== null && x !== ''), n = cells.filter((x) => typeof x === 'number');
            if (v.as === 'count') return cells.length || null;
            if (v.as === 'countNums') return n.length || null;
            if (!cells.length) return null;
            if (!n.length) return v.as === 'sum' || v.as === 'max' || v.as === 'min' || v.as === 'product' ? 0 : { error: '#DIV/0!' };
            const sum = n.reduce((a, b) => a + b, 0), mean = sum / n.length;
            switch (v.as) {
                case 'sum': return sum;
                case 'average': return mean;
                case 'max': return n.reduce((a, b) => Math.max(a, b));
                case 'min': return n.reduce((a, b) => Math.min(a, b));
                case 'product': return n.reduce((a, b) => a * b, 1);
            }
            const sample = v.as === 'stdDev' || v.as === 'var', left = n.length - (sample ? 1 : 0);
            if (left < 1) return { error: '#DIV/0!' };
            const spread = n.reduce((a, b) => a + (b - mean) * (b - mean), 0) / left;
            return v.as === 'var' || v.as === 'varp' ? spread : Math.sqrt(spread);
        }
        // The lines along one side: [{ path, records, grand }]; each group above its members for rows.
        lines(fields, records, groups) {
            const out = [];
            const walk = (list, depth, path) => {
                const f = fields[depth], parts = new Map();
                for (const r of list) {
                    const i = f.place.get(keyOf(r[f.i]));
                    if (!parts.has(i)) parts.set(i, []);
                    parts.get(i).push(r);
                }
                for (const i of [...parts.keys()].sort((a, b) => a - b)) {
                    const here = [...path, i], last = depth === fields.length - 1;
                    if (last || groups) out.push({ path: here, records: new Set(parts.get(i)) });
                    if (!last) walk(parts.get(i), depth + 1, here);
                }
            };
            if (fields.length) walk(records, 0, []);
            return out;
        }
        layout() {
            const kept = this.records.filter((r) => this.pages.every((p) => p.item === undefined || p.field.place.get(keyOf(r[p.field.i])) === p.item));
            const o = this.options, whole = new Set(kept);
            this.rowLines = this.lines(this.rowFields, kept, true);
            if (o.rowTotals !== false) this.rowLines.push({ path: [], records: whole, grand: true });
            this.columnLines = this.lines(this.columnFields, kept, false);
            if (!this.columnFields.length || o.columnTotals !== false) this.columnLines.push({ path: [], records: whole, grand: this.columnFields.length > 0 });
            const several = this.data.length > 1, real = this.columnFields.length;
            this.heads = real ? 1 + real + (several ? 1 : 0) : 1;
            // Rows of values: the labels first, then each column line's value fields.
            const table = [];
            const row = (values) => table.push(values);
            const blank = () => new Array(1 + this.columnLines.length * this.data.length).fill(null);
            if (real) {
                const top = blank();
                top[0] = several ? null : this.data[0].name;
                top[1] = 'Column Labels';
                row(top);
                for (let d = 0; d < real; d++) {
                    const line = blank();
                    if (d === real - 1 && !several) line[0] = 'Row Labels';
                    this.columnLines.forEach((l, i) => {
                        const same = i > 0 && !l.grand && !this.columnLines[i - 1].grand && this.columnLines[i - 1].path.slice(0, d + 1).join() === l.path.slice(0, d + 1).join();
                        const at = 1 + i * this.data.length;
                        if (l.grand) {
                            if (d === 0) this.data.forEach((v, k) => { line[at + k] = several ? 'Total ' + v.name : 'Grand Total'; });
                        } else if (!same) {
                            line[at] = label(this.columnFields[d].items[l.path[d]]);
                        }
                    });
                    row(line);
                }
            }
            if (several || !real) {
                const line = blank();
                line[0] = 'Row Labels';
                this.columnLines.forEach((l, i) => this.data.forEach((v, k) => { if (!l.grand) line[1 + i * this.data.length + k] = v.name; }));
                row(line);
            }
            const both = (a, b) => {
                const [less, more] = a.size < b.size ? [a, b] : [b, a];
                return [...less].filter((r) => more.has(r));
            };
            const grand = this.data.map((v) => this.total(kept, v));
            const down = this.columnLines.map((c) => this.data.map((v) => this.total([...c.records], v)));
            for (const l of this.rowLines) {
                const line = [l.grand ? 'Grand Total' : label(this.rowFields[l.path.length - 1].items[l.path[l.path.length - 1]])];
                const across = this.data.map((v) => this.total([...l.records], v));
                this.columnLines.forEach((c, i) => {
                    const records = both(l.records, c.records);
                    this.data.forEach((v, k) => {
                        const x = this.total(records, v), of = v.show && { percentOfTotal: grand[k], percentOfRow: across[k], percentOfColumn: down[i][k] }[v.show];
                        line.push(!v.show || typeof x !== 'number' ? x : typeof of === 'number' && of !== 0 ? x / of : { error: '#DIV/0!' });
                    });
                });
                row(line);
            }
            return table;
        }
        // Puts it in the sheet, over where it was.
        draw() {
            const s = this.sheet, table = this.layout(), pages = this.pages.length, top = this.r + (pages ? pages + 1 : 0);
            if (this.drawn) s.clear(areaName(this.drawn));
            const area = { r0: top, c0: this.c, r1: top + table.length - 1, c1: this.c + table[0].length - 1 };
            for (const other of s._pivots || []) {
                const d = other !== this && other.drawn;
                if (d && area.r0 <= d.r1 && d.r0 <= area.r1 && area.c0 <= d.c1 && d.c0 <= area.c1) throw new Error("pivot: '" + this.name + "' would cover '" + other.name + "'");
            }
            const text = (v) => typeof v === 'string' ? { text: v } : v;
            this.pages.forEach((p, i) => s.setRows(refName(this.r + i, this.c), [[text(p.field.name), text(p.item === undefined ? '(All)' : label(p.field.items[p.item]))]], { header: false }));
            s.setRows(refName(area.r0, area.c0), table.map((r) => r.map(text)), { header: false, formulas: false });
            s.style(areaName({ ...area, r1: area.r0 + this.heads - 1 }), { bold: true, fill: '#D9E1F2' });
            this.rowLines.forEach((l, i) => {
                const r = area.r0 + this.heads + i;
                if (l.path.length > 1) s.style(refName(r, area.c0), { indent: l.path.length - 1 });
                if (l.grand || l.path.length < this.rowFields.length) s.style(areaName({ r0: r, r1: r, c0: area.c0, c1: area.c1 }), { bold: true });
            });
            if (area.r1 >= area.r0 + this.heads) {
                this.data.forEach((v, k) => {
                    const format = v.format || (v.show ? '0.00%' : undefined);
                    for (let c = area.c0 + 1 + k; format && c <= area.c1; c += this.data.length) s.style(areaName({ r0: area.r0 + this.heads, r1: area.r1, c0: c, c1: c }), { format });
                });
            }
            this.area = area;
            this.drawn = { ...area, r0: this.r, c1: Math.max(area.c1, this.c + (pages ? 1 : 0)) };
        }
        refresh() {
            this.read();
            this.draw();
            return this;
        }

        // ---- the parts
        cacheField(f) {
            const all = f.items || this.records.map((r) => r[f.i]), numbers = all.filter((v) => typeof v === 'number'), dates = all.filter((v) => v instanceof Date);
            const blank = all.some((v) => v === null || v === ''), texts = all.some((v) => typeof v === 'string' && v !== ''), other = all.some((v) => typeof v === 'boolean' || (v && typeof v === 'object' && !(v instanceof Date)));
            const kinds = (numbers.length ? 1 : 0) + (dates.length ? 1 : 0) + (texts || other ? 1 : 0), stamp = (d) => d.toISOString().slice(0, 19), a = {};
            if (!texts && !other) {
                if (!blank) a.containsSemiMixedTypes = '0';
                if (dates.length && !numbers.length) a.containsNonDate = '0';
                a.containsString = '0';
            }
            if (dates.length) a.containsDate = 1;
            if (blank) a.containsBlank = 1;
            if (kinds > 1) a.containsMixedTypes = 1;
            const low = (list) => list.reduce((x, y) => x < y ? x : y), high = (list) => list.reduce((x, y) => x > y ? x : y);
            if (numbers.length) Object.assign(a, { containsNumber: 1, containsInteger: numbers.every(Number.isInteger) || undefined, minValue: String(low(numbers)), maxValue: String(high(numbers)) });
            else if (dates.length) Object.assign(a, { minDate: stamp(low(dates)), maxDate: stamp(new Date(high(dates).getTime() + 86400000)) });
            if (all.some((v) => typeof v === 'string' && v.length > 255)) a.longText = 1;
            return el('cacheField', { name: f.name, numFmtId: dates.length ? '14' : '0' }, el('sharedItems', f.items ? { ...a, count: String(all.length) } : a, f.items ? f.items.map((v) => this.item(v)) : ''));
        }
        item(v) {
            if (v === null || v === '') return '<m/>';
            if (typeof v === 'number') return el('n', { v: String(v) });
            if (typeof v === 'boolean') return el('b', { v: v ? '1' : '0' });
            if (v instanceof Date) return el('d', { v: v.toISOString().slice(0, 19) });
            return typeof v === 'object' ? el('e', { v: v.error }) : '<s v="' + esc(v) + '"/>';
        }
        write(pkg, main, cacheId, styles) {
            const definition = pkg.free('xl/pivotCache/pivotCacheDefinition', '.xml'), records = pkg.free('xl/pivotCache/pivotCacheRecords', '.xml'), part = pkg.free('xl/pivotTables/pivotTable', '.xml'), s = this.from;
            pkg.add(records, HEAD + el('pivotCacheRecords', { xmlns: NS.s, 'xmlns:r': NS.r, count: String(this.records.length) }, this.records.map((r) => el('r', {}, this.fields.map((f) => f.items ? el('x', { v: String(f.place.get(keyOf(r[f.i]))) }) : this.item(r[f.i]))))), TYPE + 'pivotCacheRecords+xml');
            pkg.add(definition, HEAD + el('pivotCacheDefinition', {
                xmlns: NS.s, 'xmlns:r': NS.r, 'r:id': pkg.relate(definition, 'pivotCacheRecords', records), refreshOnLoad: 1, refreshedBy: 'bro', createdVersion: 6, refreshedVersion: 6, minRefreshableVersion: 3, recordCount: String(this.records.length),
            }, [
                el('cacheSource', { type: 'worksheet' }, el('worksheetSource', s.table ? { name: s.table } : { ref: areaName(s.area), sheet: s.sheet.name })),
                el('cacheFields', { count: this.fields.length }, this.fields.map((f) => this.cacheField(f))),
            ]), TYPE + 'pivotCacheDefinition+xml');
            pkg.relate(part, 'pivotCacheDefinition', definition);
            const several = this.data.length > 1, axis = (f) => this.rowFields.includes(f) ? 'axisRow' : this.columnFields.includes(f) ? 'axisCol' : this.pages.some((p) => p.field === f) ? 'axisPage' : undefined;
            const outer = this.columnFields.slice(0, -1);
            const fields = this.fields.map((f) => {
                const a = axis(f), plain = outer.includes(f);
                return el('pivotField', { axis: a, dataField: this.data.some((v) => v.field === f) || undefined, showAll: '0', defaultSubtotal: plain ? '0' : undefined },
                    a && el('items', { count: f.items.length + (plain ? 0 : 1) }, [...f.items.map((_, i) => el('item', { x: String(i) })), plain ? '' : '<item t="default"/>']));
            });
            // An item says how many of the one before it still hold, and the rest.
            const x = (v) => v ? el('x', { v }) : '<x/>';
            const items = (lines, repeats) => {
                const out = [];
                let before = [];
                for (const l of lines) for (let k = 0; k < repeats; k++) {
                    if (l.grand || !l.path.length) {
                        out.push(el('i', { t: l.grand ? 'grand' : undefined, i: k || undefined }, x(l.grand ? 0 : k)));
                        continue;
                    }
                    let same = 0;
                    while (same < before.length && same < l.path.length - 1 && before[same] === l.path[same]) same++;
                    if (k) same = l.path.length;
                    out.push(el('i', { r: same || undefined, i: k || undefined }, l.path.slice(same).map(x).join('') + (repeats > 1 ? x(k) : '')));
                    before = l.path;
                }
                return out;
            };
            const rows = items(this.rowLines, 1), columns = this.columnFields.length || several ? items(this.columnLines, this.data.length) : ['<i/>'], real = this.columnFields.length;
            const list = (name, item, all) => all.length ? el(name, { count: all.length }, all.map((v) => item(v))) : '';
            pkg.add(part, HEAD + el('pivotTableDefinition', {
                xmlns: NS.s, name: this.name, cacheId, applyNumberFormats: '0', applyBorderFormats: '0', applyFontFormats: '0', applyPatternFormats: '0', applyAlignmentFormats: '0', applyWidthHeightFormats: 1, dataCaption: 'Values',
                updatedVersion: 6, minRefreshableVersion: 3, useAutoFormatting: 1, rowGrandTotals: this.options.columnTotals === false && real ? '0' : undefined, colGrandTotals: this.options.rowTotals === false ? '0' : undefined, itemPrintTitles: 1, createdVersion: 6, indent: '0', outline: 1, outlineData: 1, multipleFieldFilters: '0',
            }, [
                el('location', { ref: areaName(this.area), firstHeaderRow: real || !several ? 1 : '0', firstDataRow: this.heads, firstDataCol: 1, rowPageCount: this.pages.length || undefined, colPageCount: this.pages.length ? 1 : undefined }),
                el('pivotFields', { count: fields.length }, fields),
                list('rowFields', (f) => el('field', { x: String(f.i) }), this.rowFields), el('rowItems', { count: rows.length }, rows),
                list('colFields', (i) => el('field', { x: String(i) }), [...this.columnFields.map((f) => f.i), ...(several ? [-2] : [])]), el('colItems', { count: columns.length }, columns),
                list('pageFields', (p) => el('pageField', { fld: String(p.field.i), item: p.item === undefined ? undefined : String(p.item), hier: -1 }), this.pages),
                list('dataFields', (v) => el('dataField', {
                    name: v.name, fld: String(v.field.i), subtotal: v.as === 'sum' ? undefined : v.as, showDataAs: v.show && SHOWN[v.show], baseField: '0', baseItem: '0', numFmtId: formatId(styles, v.format || (v.show ? '0.00%' : '')),
                }), this.data),
                el('pivotTableStyleInfo', { name: this.options.style || 'PivotStyleLight16', showRowHeaders: 1, showColHeaders: 1, showRowStripes: '0', showColStripes: '0', showLastColumn: 1 }),
            ]), TYPE + 'pivotTable+xml');
            pkg.relate(this.sheet._written, 'pivotTable', part);
            return el('pivotCache', { cacheId, 'r:id': pkg.relate(main, 'pivotCacheDefinition', definition) });
        }
        describe() {
            return {
                name: this.name, range: areaName(this.drawn), source: this.from.table || P.quoteSheet(this.from.sheet.name) + '!' + areaName(this.from.area), rows: this.rowFields.map((f) => f.name), columns: this.columnFields.map((f) => f.name),
                values: this.data.map((v) => ({ field: v.field.name, as: v.as, name: v.name, ...(v.show ? { show: v.show } : {}), ...(v.format ? { format: v.format } : {}) })),
                filters: this.pages.map((p) => p.item === undefined ? { field: p.field.name } : { field: p.field.name, value: p.field.items[p.item] }),
            };
        }
    }
    // The number a format has in the styles part, which its cells have put there.
    const COMMON = { '0': 1, '0.00': 2, '#,##0': 3, '#,##0.00': 4, '0%': 9, '0.00%': 10, '0.00E+00': 11 };
    const formatId = (styles, format) => {
        if (!format) return undefined;
        const code = P.checkStyle({ format }).format;
        if (code in COMMON) return COMMON[code];
        for (const m of styles.matchAll(/<numFmt numFmtId="(\d+)" formatCode="([^"]*)"/g)) if (m[2] === esc(code)) return m[1];
        return undefined;
    };

    // ---- those of a file ---------------------------------------------------------------------

    const itemOf = (n) => {
        const v = n.attrs.v;
        return n.name === 'm' ? null : n.name === 'n' ? Number(v) : n.name === 'b' ? v === '1' || v === 'true' : n.name === 'd' ? new Date(/Z$/.test(v) ? v : v + 'Z') : n.name === 'e' ? { error: v } : v;
    };
    const readPivot = (reader, part) => {
        const root = reader.xml(part), cachePart = reader.related(part, 'pivotCacheDefinition'), cache = cachePart && reader.xml(cachePart), from = kid(kid(cache, 'cacheSource'), 'worksheetSource');
        const fields = kids(kid(cache, 'cacheFields'), 'cacheField').map((f) => ({ name: f.attrs.name, items: kids(kid(f, 'sharedItems')).map(itemOf) }));
        const own = kids(kid(root, 'pivotFields'), 'pivotField'), nameOf = (i) => own[i] && own[i].attrs.name ? own[i].attrs.name : (fields[i] || { name: '' }).name;
        const side = (name) => kids(kid(root, name), 'field').map((f) => Number(f.attrs.x)).filter((i) => i >= 0).map(nameOf);
        const source = !from ? '' : from.attrs.name || (from.attrs.sheet ? P.quoteSheet(from.attrs.sheet) + '!' : '') + (from.attrs.ref || '');
        return {
            name: root.attrs.name || '', range: (kid(root, 'location') || { attrs: { ref: '' } }).attrs.ref, source, rows: side('rowFields'), columns: side('colFields'),
            values: kids(kid(root, 'dataFields'), 'dataField').map((d) => {
                const show = Object.keys(SHOWN).find((k) => SHOWN[k] === d.attrs.showDataAs), v = { field: nameOf(Number(d.attrs.fld)), as: d.attrs.subtotal || 'sum', name: d.attrs.name || '' };
                return show ? { ...v, show } : v;
            }),
            filters: kids(kid(root, 'pageFields'), 'pageField').map((p) => {
                const i = Number(p.attrs.fld), item = p.attrs.item !== undefined && own[i] ? kids(kid(own[i], 'items'), 'item')[Number(p.attrs.item)] : null, field = nameOf(i);
                return item && item.attrs.x !== undefined && fields[i] ? { field, value: fields[i].items[Number(item.attrs.x)] } : { field };
            }),
        };
    };

    const { toBytes } = Workbook.prototype;
    const define = (to, members) => Object.defineProperties(to.prototype, Object.getOwnPropertyDescriptors(members));
    define(Sheet, {
        // { source, rows, columns, values, filters, ... } with its corner at a cell.
        pivot(ref, options) {
            const p = new Pivot(this, ref, options || {});
            p.draw();
            (this._pivots = this._pivots || []).push(p);
            return this;
        },
        get pivots() {
            const file = this._part && this._book._file, old = file ? file.rels(this._part).filter((r) => r.type === 'pivotTable' && !r.external && file.has(r.target)).map((r) => readPivot(file, r.target)) : [];
            return [...old, ...(this._pivots || []).map((p) => p.describe())];
        },
    });
    define(Workbook, {
        _freePivotName() {
            const names = new Set(this.sheets.flatMap((s) => s.pivots.map((p) => p.name.toLowerCase())));
            for (let i = 1; ; i++) if (!names.has('pivottable' + i)) return 'PivotTable' + i;
        },
        // Works those made here out again, from what their sources have now.
        refreshPivots() {
            for (const s of this.sheets) for (const p of s._pivots || []) p.refresh();
            return this;
        },
        toBytes(options) { return toBytes.call(this.refreshPivots(), options); },
        // Writes them once the sheets and styles are in the package: the pivotCache
        // elements to go beside `caches`, those of the file.
        _writePivots(pkg, main, caches) {
            let id = 0, out = '';
            for (const m of caches.matchAll(/cacheId="(\d+)"/g)) id = Math.max(id, Number(m[1]));
            const styles = pkg.parts.get('xl/styles.xml').data;
            this.sheets.forEach((s, i) => {
                s._written = 'xl/worksheets/sheet' + (i + 1) + '.xml';
                for (const p of s._pivots || []) out += p.write(pkg, main, ++id, styles);
            });
            return out;
        },
    });
})();
