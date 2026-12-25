// Charts on slides, for js/office_slides.js: each a chart part with the workbook its
// numbers are in, so that PowerPoint can edit them. bro.sheet makes and reads both.

(function () {
    const office = globalThis.__bro_office;
    const { NS, el, kids, kid, path, sig, needColor } = office;
    const { Slides, box } = office.slides;
    const CHART = 'application/vnd.openxmlformats-officedocument.drawingml.chart+xml', BOOK = 'application/vnd.openxmlformats-officedocument.spreadsheetml.sheet';

    // A chart's options, as Sheet.chart takes them but with values for ranges, as
    // { xml, book }: the part without its workbook's name, and the workbook.
    const chartOf = (given, look) => {
        const { sheet } = globalThis.bro, P = office.sheetParts;
        if (!given || typeof given !== 'object') throw new TypeError("slides: a chart is { type, data: [['', '2025'], ['Tea', 4]] }, or with series");
        const mixed = (given.series || []).find((s) => s && s.type && s.type !== given.type);
        if (mixed) throw new TypeError('slides: a chart of several kinds is kept as it is in its file, not written new');
        for (const v of [given.data, given.categories, ...(given.series || []).flatMap((s) => [s && s.values, s && s.categories])]) if (typeof v === 'string') throw new TypeError("slides: a chart's data are values, not the range '" + v + "'");
        const book = sheet.create(), page = book.add('Sheet1');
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
            look.color && el('a:solidFill', {}, el('a:srgbClr', { val: needColor(look.color, 'slides') })), look.font && el('a:latin', { typeface: look.font }),
        ]);
        const text = look.size || look.color || look.font ? el('c:txPr', {}, '<a:bodyPr/><a:lstStyle/>' + el('a:p', {}, el('a:pPr', {}, font) + '<a:endParaRPr lang="en-US"/>')) : '';
        return { xml: P.chartPart(o, series).replace(/<\/c:chartSpace>\s*$/, () => text + '<c:externalData r:id="rId1"><c:autoUpdate val="0"/></c:externalData></c:chartSpace>'), book };
    };

    Slides.prototype.chart = function (id, o) {
        const { xml, book } = chartOf(o.chart, o), pkg = this.pkg, b = this.place(o, this.w - 1.4, this.h - 2.3);
        const part = pkg.add(pkg.free('ppt/charts/chart', '.xml'), xml, CHART), inside = pkg.add(pkg.free('ppt/embeddings/Microsoft_Excel_Sheet', '.xlsx'), book.toBytes(), BOOK);
        pkg.relate(part, 'package', inside, { id: 'rId1' });
        return el('p:graphicFrame', {}, [
            el('p:nvGraphicFramePr', {}, el('p:cNvPr', { id, name: o.name || 'Chart ' + id, descr: o.alt }) + '<p:cNvGraphicFramePr><a:graphicFrameLocks noGrp="1"/></p:cNvGraphicFramePr><p:nvPr/>'), box('p:xfrm', { ...b, rotate: undefined }),
            el('a:graphic', {}, el('a:graphicData', { uri: NS.c }, el('c:chart', { 'xmlns:c': NS.c, 'r:id': this.relate('chart', part) }))),
        ]);
    };

    // A chart part as the options that make it, or null.
    office.slides.readChart = (root) => {
        if (!globalThis.bro.sheet || !kids(root).length) return null;
        const c = office.readChart(root);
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
})();
