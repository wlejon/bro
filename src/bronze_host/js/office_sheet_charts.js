// Charts of bro.sheet's sheets: made from ranges or from values, and read with the
// values they show (docs/sheet-data-api.js).

(function () {
    const office = globalThis.__bro_office;
    const P = office.sheetParts;
    const { kids, kid, path, textOf } = office;
    const Sheet = globalThis.bro.sheet.Sheet;

    // ---- reading -----------------------------------------------------------------------

    // The items a numRef, strRef, numLit or strLit has, with gaps as null.
    const pointsOf = (node) => {
        if (!node) return null;
        const multi = kid(node, 'c:multiLvlStrRef');
        const ref = kid(node, 'c:numRef') || kid(node, 'c:strRef') || multi, f = ref && kid(ref, 'c:f');
        let cache = ref ? kid(ref, 'c:numCache') || kid(ref, 'c:strCache') || kid(ref, 'c:multiLvlStrCache') : kid(node, 'c:numLit') || kid(node, 'c:strLit');
        const texts = !cache || cache.name === 'c:strCache' || cache.name === 'c:strLit' || !!multi;
        const count = Number(((cache && kid(cache, 'c:ptCount')) || { attrs: { val: 0 } }).attrs.val), format = textOf(kid(cache, 'c:formatCode'));
        if (multi && cache) cache = kid(cache, 'c:lvl');
        const data = new Array(Math.min(Math.max(0, Math.floor(count) || 0), P.MAX_ROW)).fill(null);
        for (const pt of kids(cache, 'c:pt')) {
            const i = Number(pt.attrs.idx), v = textOf(kid(pt, 'c:v'));
            if (i < data.length) data[i] = texts ? v : Number.isFinite(Number(v)) && v !== '' ? Number(v) : null;
        }
        return { ref: f ? textOf(f) : '', data, format: format && format !== 'General' ? format : undefined };
    };
    const colorOf = (ser, line) => {
        const sp = kid(ser, 'c:spPr'), c = path(sp, 'a:solidFill', 'a:srgbClr') || (line && path(sp, 'a:ln', 'a:solidFill', 'a:srgbClr'));
        return c && c.attrs.val ? '#' + c.attrs.val.toUpperCase() : undefined;
    };
    const titleOf = (n) => {
        const t = kid(n, 'c:title');
        if (!t) return '';
        const rich = path(t, 'c:tx', 'c:rich');
        return rich ? kids(rich, 'a:p').map((p) => textOf({ children: kids(p).filter((r) => r.name === 'a:r' || r.name === 'a:fld').map((r) => kid(r, 'a:t')).filter((x) => x) })).join('\n') : (pointsOf(kid(t, 'c:tx')) || { data: [] }).data.join(' ');
    };
    // A chart part as { type, title, series: [{ name, values, categories, data, labels }], x, y, stacked, legend }.
    // Those of several kinds have `type` on each of their series too.
    const readChart = (root) => {
        const chart = kid(root, 'c:chart'), area = kid(chart, 'c:plotArea'), plots = kids(area).filter((n) => /Chart$/.test(n.name));
        if (!plots.length) return null;
        const kindOf = (plot) => {
            const kind = plot.name.slice(2, -5).replace(/3D$/, ''), dir = kid(plot, 'c:barDir');
            return kind === 'bar' && dir && dir.attrs.val === 'col' ? 'column' : kind;
        };
        const out = { type: kindOf(plots[0]), title: titleOf(chart), series: [] };
        for (const plot of plots) {
            const type = kindOf(plot);
            for (const s of kids(plot, 'c:ser')) {
                const tx = kid(s, 'c:tx'), named = tx && (kid(tx, 'c:v') ? { data: [textOf(kid(tx, 'c:v'))], ref: '' } : pointsOf(tx));
                const values = pointsOf(kid(s, 'c:val') || kid(s, 'c:yVal')) || { ref: '', data: [] }, categories = pointsOf(kid(s, 'c:cat') || kid(s, 'c:xVal')), sizes = pointsOf(kid(s, 'c:bubbleSize'));
                const one = { name: named ? named.data.filter((x) => x !== null).join(' ') : '', values: values.ref, categories: categories ? categories.ref : '', data: values.data, labels: categories ? categories.data : [] };
                if (named && named.ref) one.nameRef = named.ref;
                if (values.format) one.format = values.format;
                if (sizes) one.sizes = sizes.data;
                if (colorOf(s, true)) one.color = colorOf(s, true);
                if (plots.length > 1) one.type = type;
                out.series.push(one);
            }
        }
        const grouping = kid(plots[0], 'c:grouping'), legend = kid(chart, 'c:legend');
        if (grouping && /tacked/.test(grouping.attrs.val || '')) out.stacked = grouping.attrs.val === 'percentStacked' ? 'percent' : true;
        out.legend = legend ? { r: 'right', l: 'left', t: 'top', b: 'bottom', tr: 'right' }[(kid(legend, 'c:legendPos') || { attrs: {} }).attrs.val || 'r'] : false;
        const axes = kids(area).filter((n) => /^c:(cat|val|date|ser)Ax$/.test(n.name));
        const axis = (n) => {
            const a = {}, s = kid(n, 'c:scaling'), t = titleOf(n);
            if (t) a.title = t;
            for (const k of ['min', 'max']) if (kid(s, 'c:' + k)) a[k] = Number(kid(s, 'c:' + k).attrs.val);
            return a;
        };
        if (axes[0]) out.x = axis(axes[0]);
        if (axes[1]) out.y = axis(axes[1]);
        return out;
    };
    office.readChart = readChart;
    const readCharts = (reader, part) => {
        const rels = new Map(reader.rels(part).map((r) => [r.id, r])), out = [];
        for (const a of kids(reader.xml(part))) {
            const c = path(a, 'xdr:graphicFrame', 'a:graphic', 'a:graphicData', 'c:chart'), rel = c && rels.get(c.attrs['r:id']), from = kid(a, 'xdr:from');
            const chart = rel && !rel.external && reader.has(rel.target) ? readChart(reader.xml(rel.target)) : null;
            if (chart) out.push({ at: from ? P.refName(Number(textOf(kid(from, 'xdr:row'))), Number(textOf(kid(from, 'xdr:col')))) : 'A1', ...chart });
        }
        return out;
    };

    // ---- from values ------------------------------------------------------------------------

    // Values that are in no cell stand in the chart itself.
    const literal = (list) => ({ ref: '', cells: list.map((v) => v instanceof Date ? v.getTime() / 86400000 + 25569 : typeof v === 'boolean' ? Number(v) : v === undefined ? null : v), format: list.some((v) => v instanceof Date) ? 'yyyy-mm-dd' : undefined });
    const plainPart = P.chartPart;
    const chartXml = (o, series) => plainPart(o, series)
        .replace(/<c:numRef><c:f\/><c:numCache>([^]*?)<\/c:numCache><\/c:numRef>/g, '<c:numLit>$1</c:numLit>')
        .replace(/<c:strRef><c:f\/><c:strCache>([^]*?)<\/c:strCache><\/c:strRef>/g, '<c:strLit>$1</c:strLit>');
    P.chartPart = chartXml;

    const define = (members) => Object.defineProperties(Sheet.prototype, Object.getOwnPropertyDescriptors(members));
    const isRef = (v) => typeof v === 'string';
    const ranged = Sheet.prototype._chartSeries;
    define({
        chart(options) {
            const o = { type: 'column', width: 640, height: 360, ...options };
            if (!P.CHARTS.includes(o.type)) throw new TypeError('chart: type is ' + P.CHARTS.join(', ') + "; not '" + o.type + "'");
            if (!o.data && !o.series) throw new TypeError('chart: data (a range with a header and a column of categories) or series is needed');
            if (Array.isArray(o.data)) {  // rows as a range would have them
                const [head, ...rows] = o.data;
                if (!Array.isArray(head) || !rows.length) throw new TypeError('chart: data is a range, or rows with a header: [["", "2023"], ["Tea", 4]]');
                o.categories = rows.map((r) => r[0]);
                o.series = head.slice(1).map((name, i) => ({ name: String(name), values: rows.map((r) => r[i + 1]), color: o.colors && o.colors[i % o.colors.length] }));
                delete o.data;
            }
            if (o.data) this._chartRange(o.data);
            for (const s of o.series || []) {
                if (!s.values) throw new TypeError('chart: a series has values, a range or an array');
                for (const v of [s.values, s.categories, o.categories]) if (isRef(v)) this._chartRange(v);
            }
            const u = this._cells.used(this._index);
            o.at = o.at ? P.areaName(P.needRef(o.at)) : P.refName(u ? u[0] : 0, u ? u[3] + 2 : 0);
            this._charts.push(o);
            return this;
        },
        _chartSeries(o) {
            if (!o.series) return ranged.call(this, o);
            const of = (v) => {
                if (!v) return null;
                if (!isRef(v)) return literal(Array.from(v));
                const r = this._chartRange(v);
                return this._chartCells(r.sheet, r.area);
            };
            return o.series.map((s) => ({ name: s.name, color: s.color, values: of(s.values), categories: of(s.categories || o.categories) }));
        },
        get charts() {
            const part = this._part && this._book._file.related(this._part, 'drawing');
            const old = part ? readCharts(this._book._file, part) : [];
            return [...old, ...this._charts.map((o) => ({
                at: o.at, type: o.type, title: o.title || '',
                series: this._chartSeries(o).map((s) => ({
                    name: s.nameRef ? String(s.nameRef.cells[0]) : s.name || '', values: s.values.ref, categories: s.categories ? s.categories.ref : '', data: s.values.cells, labels: s.categories ? s.categories.cells : [],
                })),
            }))];
        },
    });

    // ---- in documents and on slides -----------------------------------------------------------

    // A chart's options, as Sheet.chart takes them but with values for ranges, as
    // { xml, book }: the part, whose workbook is to be its relationship rId1, and the
    // workbook, so that Office can edit the numbers. `look` is the text's { size, color,
    // font }; `where` is who says what is wrong.
    const chartWith = (given, look, where) => {
        const { el, sig, needColor } = office;
        if (!given || typeof given !== 'object') throw new TypeError(where + ": a chart is { type, data: [['', '2025'], ['Tea', 4]] }, or with series");
        const mixed = (given.series || []).find((s) => s && s.type && s.type !== given.type);
        if (mixed) throw new TypeError(where + ': a chart of several kinds is kept as it is in its file, not written new');
        for (const v of [given.data, given.categories, ...(given.series || []).flatMap((s) => [s && s.values, s && s.categories])]) if (typeof v === 'string') throw new TypeError(where + ": a chart's data are values, not the range '" + v + "'");
        const book = globalThis.bro.sheet.create(), page = book.add('Sheet1');
        const [o] = page.chart({ ...given, at: undefined })._charts;
        page._charts = [];
        // The categories in a column, and after them the values of each series that has them.
        const columns = [], places = o.series.map((s) => {
            const values = Array.from(s.values), own = s.categories || o.categories, categories = own ? Array.from(own) : null;
            let c = null;
            if (categories) {
                const key = sig(categories);
                c = columns.findIndex((x) => x.key === key);
                if (c < 0) c = columns.push({ key, cells: ['', ...categories] }) - 1;
            }
            return { s, c, v: columns.push({ cells: [s.name === undefined ? '' : String(s.name), ...values] }) - 1, count: values.length, labels: categories ? categories.length : 0 };
        });
        const rows = Array.from({ length: Math.max(...columns.map((c) => c.cells.length)) }, (_, r) => columns.map((c) => c.cells[r] === undefined || c.cells[r] === '' ? null : c.cells[r]));
        page.setRows('A1', rows, { formulas: false, header: false });
        const cells = (c, r0, r1) => page._chartCells(page, { r0, r1: Math.max(r0, r1), c0: c, c1: c });
        const series = places.map(({ s, c, v, count, labels }) => ({ name: s.name, nameRef: s.name === undefined || s.name === '' ? null : cells(v, 0, 0), color: s.color, values: cells(v, 1, count), categories: c === null || !labels ? null : cells(c, 1, labels) }));
        const font = el('a:defRPr', { sz: look.size ? Math.round(look.size * 100) : undefined }, [
            look.color && el('a:solidFill', {}, el('a:srgbClr', { val: needColor(look.color, where) })), look.font && el('a:latin', { typeface: look.font }),
        ]);
        const text = look.size || look.color || look.font ? el('c:txPr', {}, '<a:bodyPr/><a:lstStyle/>' + el('a:p', {}, el('a:pPr', {}, font) + '<a:endParaRPr lang="en-US"/>')) : '';
        return { xml: P.chartPart(o, series).replace(/<\/c:chartSpace>\s*$/, () => text + '<c:externalData r:id="rId1"><c:autoUpdate val="0"/></c:externalData></c:chartSpace>'), book };
    };

    // A chart part as the options that make it, or null.
    const chartValues = (root) => {
        const { sig } = office, c = kids(root).length ? readChart(root) : null;
        if (!c) return null;
        const shared = c.series.length > 0 && c.series.every((s) => sig(s.labels) === sig(c.series[0].labels)), out = { type: c.type, title: c.title };
        if (shared && c.series[0].labels.length) out.categories = c.series[0].labels;
        out.series = c.series.map((s) => ({ name: s.name, values: s.data, ...(shared || !s.labels.length ? {} : { categories: s.labels }), ...(s.color ? { color: s.color } : {}), ...(s.type ? { type: s.type } : {}) }));
        for (const k of ['stacked', 'legend', 'x', 'y']) if (c[k] !== undefined && sig(c[k]) !== '{}') out[k] = c[k];
        const plot = kids(path(root, 'c:chart', 'c:plotArea')).find((n) => /Chart$/.test(n.name)), first = kid(plot, 'c:ser'), shown = kid(first, 'c:dLbls') || kid(plot, 'c:dLbls'), mark = path(first, 'c:marker', 'c:symbol');
        const on = (n) => !!n && n.attrs.val !== '0' && n.attrs.val !== 'false';
        if (on(kid(shown, 'c:showPercent'))) out.labels = 'percent';
        else if (on(kid(shown, 'c:showVal'))) out.labels = true;
        if (on(kid(first, 'c:smooth'))) out.smooth = true;
        if (c.type === 'line' && on(kid(plot, 'c:marker')) && !(mark && mark.attrs.val === 'none')) out.markers = true;
        if (c.type === 'scatter' && !path(first, 'c:spPr', 'a:ln', 'a:noFill')) out.lines = true;
        return out;
    };
    Object.assign(office, {
        chartWith, chartValues, CHART: 'application/vnd.openxmlformats-officedocument.drawingml.chart+xml', BOOK: 'application/vnd.openxmlformats-officedocument.spreadsheetml.sheet',
    });
})();
