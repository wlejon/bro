// Charts of OpenDocument files, which .ods and .odp share: each an object in the
// file with its own content, whose numbers come from the sheet's cells or from a
// table of its own. A chart here is { type, title, stacked, legend, labels, markers,
// smooth, lines, x, y, series: [{ name, nameRef, color, type, values, categories }] }
// with a range as { ref, cells, format }, `ref` as in a formula or ''.

(function () {
    const office = globalThis.__bro_office;
    const { Odf, esc, el, kids, kid, path, textOf } = office;
    const { pt, pts, rgb, fromRgb, textAttrs } = Odf;
    const MIME = 'application/vnd.oasis.opendocument.chart';
    const HEAD = '<?xml version="1.0" encoding="UTF-8"?>\n';
    const DECLARED = { ...Object.fromEntries(Object.entries(Odf.NS).map(([k, v]) => ['xmlns:' + k, v])), 'xmlns:chart': 'urn:oasis:names:tc:opendocument:xmlns:chart:1.0' };
    const CLASSES = { column: 'bar', bar: 'bar', line: 'line', area: 'area', pie: 'circle', doughnut: 'ring', scatter: 'scatter', radar: 'radar' };
    const TYPES = { bar: 'column', line: 'line', area: 'area', circle: 'pie', ring: 'doughnut', scatter: 'scatter', radar: 'radar', 'filled-radar': 'radar' };
    const PALETTE = ['#4472C4', '#ED7D31', '#A5A5A5', '#FFC000', '#5B9BD5', '#70AD47', '#264478', '#9E480E', '#636363', '#997300'];
    const LOCAL = 'local-table';
    const sheetParts = () => {
        if (!office.sheetParts) void globalThis.bro.sheet;  // which is made at its first use
        return office.sheetParts;
    };

    // ---- writing -----------------------------------------------------------------------

    // `address(ref)` answers a range as OpenDocument has it, or null for one that is
    // not in the file; when one of the chart's is not, it takes all from its own table.
    // `width` and `height` are points, `look` the text's { size, color, font }.
    const chartXml = (c, width, height, address, look = {}) => {
        const P = sheetParts(), styles = [], round = c.type === 'pie' || c.type === 'doughnut', points = c.type === 'scatter';
        if (!CLASSES[c.type]) throw new TypeError("a chart of the kind '" + c.type + "' has no place in an OpenDocument file");
        const style = (chart, graphic, text) => {
            const name = 'ch' + (styles.length + 1);
            styles.push(el('style:style', { 'style:name': name, 'style:family': 'chart' }, [el('style:chart-properties', chart), graphic && el('style:graphic-properties', graphic), text && el('style:text-properties', text)]));
            return name;
        };
        const text = (more) => textAttrs({ size: look.size, color: look.color, font: look.font, ...more });

        // The chart's own table: the categories, then each series, in a scatter after its x.
        const labelled = c.series.find((s) => s.categories && s.categories.cells.length), labels = !points && labelled ? labelled.categories : null;
        const columns = [{ name: '', cells: labels ? labels.cells : [], format: labels && labels.format, texts: true }];
        const own = c.series.map((s) => {
            const x = points && s.categories ? columns.push({ name: '', cells: s.categories.cells }) - 1 : null, name = s.name || (s.nameRef && s.nameRef.cells[0] !== null ? String(s.nameRef.cells[0]) : '');
            return { x, y: columns.push({ name, cells: s.values.cells }) - 1, name };
        });
        const rows = Math.max(1, ...columns.map((k) => k.cells.length));
        const said = (s) => !s.name || (s.nameRef && address(s.nameRef.ref || ''));
        const linked = c.series.length > 0 && c.series.every((s) => address(s.values.ref) && said(s) && (!points || !s.categories || address(s.categories.ref))) && (!labels || !!address(labels.ref));
        const at = (column, r0, r1) => LOCAL + '.$' + P.colName(column) + '$' + (r0 + 1) + (r1 > r0 ? ':.$' + P.colName(column) + '$' + (r1 + 1) : '');
        const cell = (v, k) => {
            if (v === null || v === undefined || v === '') return k.texts ? '<table:table-cell><text:p/></table:table-cell>' : '<table:table-cell office:value-type="float" office:value="NaN"><text:p>NaN</text:p></table:table-cell>';
            const day = k.texts && typeof v === 'number' && k.format && office.dateKind(k.format) === 1, shown = day ? new Date(Math.round((v - 25569) * 86400000)).toISOString().slice(0, 10) : String(v);
            return typeof v === 'number' && !k.texts ? el('table:table-cell', { 'office:value-type': 'float', 'office:value': String(v) }, el('text:p', {}, shown)) : el('table:table-cell', { 'office:value-type': 'string' }, el('text:p', {}, esc(shown)));
        };
        const row = (cells) => el('table:table-row', {}, cells);
        const table = el('table:table', { 'table:name': LOCAL }, [
            '<table:table-header-columns><table:table-column/></table:table-header-columns>', el('table:table-columns', {}, el('table:table-column', { 'table:number-columns-repeated': columns.length - 1 })),
            el('table:table-header-rows', {}, row(columns.map((k) => el('table:table-cell', { 'office:value-type': k.name ? 'string' : undefined }, el('text:p', {}, esc(k.name)))))),
            el('table:table-rows', {}, Array.from({ length: rows }, (_, r) => row(columns.map((k) => cell(k.cells[r], k))))),
        ]);

        const axisOf = (v) => typeof v === 'string' ? { title: v } : v || {};
        const axis = (side, given, inner) => {
            const a = axisOf(given), bound = (v) => v === undefined ? undefined : String(v);
            return el('chart:axis', { 'chart:dimension': side, 'chart:name': 'primary-' + side, 'chart:style-name': style({ 'chart:display-label': 'true', 'chart:minimum': bound(a.min), 'chart:maximum': bound(a.max), 'chart:logarithmic': 'false' }, { 'svg:stroke-color': '#b3b3b3' }, text()) }, [
                a.title && el('chart:title', { 'chart:style-name': style({}, null, text({ bold: true })) }, el('text:p', {}, esc(a.title))), inner,
            ]);
        };
        const series = c.series.map((s, i) => {
            const type = s.type && CLASSES[s.type] ? s.type : c.type, stroked = type === 'line' || type === 'scatter' || type === 'radar', color = rgb(s.color || PALETTE[i % PALETTE.length]), { x, y, name } = own[i], count = s.values.cells.length;
            const line = type === 'scatter' ? !!c.lines : true, marks = type === 'scatter' || (type === 'line' && c.markers);
            const drawn = stroked ? { 'draw:stroke': line ? 'solid' : 'none', 'svg:stroke-width': '2.25pt', 'svg:stroke-color': color, 'draw:fill-color': color } : { 'draw:stroke': 'none', 'draw:fill': 'solid', 'draw:fill-color': color };
            return el('chart:series', {
                'chart:style-name': style({ 'chart:symbol-type': stroked ? marks ? 'automatic' : 'none' : undefined, 'chart:data-label-number': c.labels ? c.labels === 'percent' && round ? 'percentage' : 'value' : undefined }, drawn, text()),
                'chart:values-cell-range-address': linked ? address(s.values.ref) : at(y, 1, count), 'chart:label-cell-address': linked ? (s.nameRef ? address(s.nameRef.ref) : undefined) : name ? at(y, 0, 0) : undefined, 'chart:class': 'chart:' + CLASSES[type],
            }, [
                points && s.categories && el('chart:domain', { 'table:cell-range-address': linked ? address(s.categories.ref) : at(x, 1, s.categories.cells.length) }),
                ...(round ? s.values.cells.map((_, k) => el('chart:data-point', { 'chart:style-name': style({}, { 'draw:fill': 'solid', 'draw:fill-color': rgb(PALETTE[k % PALETTE.length]) }) })) : [count && el('chart:data-point', { 'chart:repeated': count })]),
            ]);
        });
        const legend = c.legend === undefined ? c.series.length > 1 || round ? 'right' : false : c.legend === true ? 'right' : c.legend, base = text(), size = { 'svg:width': pt(width), 'svg:height': pt(height) };
        const plot = style({
            'chart:vertical': c.type === 'bar' ? 'true' : undefined, 'chart:stacked': c.stacked && c.stacked !== 'percent' ? 'true' : undefined, 'chart:percentage': c.stacked === 'percent' ? 'true' : undefined,
            'chart:interpolation': c.smooth ? 'cubic-spline' : undefined, 'chart:treat-empty-cells': 'leave-gap', 'chart:include-hidden-cells': 'false', 'chart:gap-width': '100', 'chart:overlap': c.stacked ? '100' : undefined,
        });
        const chart = el('chart:chart', { ...size, 'chart:class': 'chart:' + CLASSES[c.type], 'chart:style-name': style({}, { 'draw:stroke': 'none', 'draw:fill': 'none' }, base) }, [
            c.title && el('chart:title', { 'chart:style-name': style({}, null, text({ size: look.size ? look.size * 1.2 : 14, bold: true })) }, String(c.title).split('\n').map((t) => el('text:p', {}, esc(t)))),
            legend && el('chart:legend', { 'chart:legend-position': { right: 'end', left: 'start', top: 'top', bottom: 'bottom' }[legend] || 'end', 'chart:style-name': style({}, null, base) }),
            el('chart:plot-area', { 'chart:style-name': plot, 'chart:data-source-has-labels': linked ? undefined : 'both' }, [
                axis('x', c.x, labels ? el('chart:categories', { 'table:cell-range-address': linked ? address(labels.ref) : at(0, 1, labels.cells.length) }) : ''),
                axis('y', c.y, el('chart:grid', { 'chart:class': 'major', 'chart:style-name': style({}, { 'svg:stroke-color': '#d9d9d9' }) })), ...series,
            ]), table,
        ]);
        return HEAD + el('office:document-content', { ...DECLARED, 'office:version': '1.3' }, [el('office:automatic-styles', {}, styles), el('office:body', {}, el('office:chart', {}, chart))]);
    };

    // The draw:frame of a chart, which goes into the file of `w`. `refs`: the ranges of
    // the sheets it takes its numbers from.
    const chartFrame = (w, attrs, xml, alt, refs = []) => el('draw:frame', { 'draw:name': 'Chart ' + ++w.count, ...attrs }, [
        el('draw:object', { 'xlink:href': './' + w.object(xml, MIME), 'xlink:type': 'simple', 'xlink:show': 'embed', 'xlink:actuate': 'onLoad', 'draw:notify-on-update-of-ranges': refs.length ? refs.join(' ') : undefined }),
        alt && '<svg:desc>' + esc(alt) + '</svg:desc>',
    ]);

    // A chart's options with values and no ranges, as a slide has them, as a chart here.
    const chartOf = (given) => {
        sheetParts();
        if (!given || typeof given !== 'object') throw new TypeError("slides: a chart is { type, data: [['', '2025'], ['Tea', 4]] }, or with series");
        const page = globalThis.bro.sheet.create().add('Sheet1'), all = [given.data, given.categories, ...(given.series || []).flatMap((s) => [s && s.values, s && s.categories])];
        if (all.some((v) => typeof v === 'string')) throw new TypeError("slides: a chart's data are values, not ranges");
        const [o] = page.chart({ ...given, type: given.type === 'radar' ? 'line' : given.type || 'column', at: undefined })._charts;
        return { ...given, type: given.type || 'column', series: page._chartSeries(o).map((s, i) => ({ ...s, type: ((given.series || [])[i] || {}).type })) };
    };

    // ---- reading ------------------------------------------------------------------------

    // The content of the object a draw:frame holds, or null.
    const objectOf = (archive, frame) => {
        for (const n of kids(frame, 'draw:object')) {
            const part = (n.attrs['xlink:href'] || '').replace(/^\.\//, '').replace(/\/$/, '') + '/content.xml';
            if (archive.has(part)) return office.parseXml(archive.read(part));
        }
        return null;
    };
    // The cells of a chart's own table.
    const gridOf = (table) => {
        const out = [];
        const walk = (n) => {
            for (const r of kids(n)) {
                if (r.name === 'table:table-header-rows' || r.name === 'table:table-rows') walk(r);
                if (r.name !== 'table:table-row') continue;
                const line = [];
                for (const c of kids(r)) {
                    const v = Number(c.attrs['office:value']), text = kids(c, 'text:p').map(textOf).join('\n');
                    for (let i = Math.min(1000, Number(c.attrs['table:number-columns-repeated'] || 1)); i > 0; i--) line.push(c.attrs['office:value-type'] === 'float' ? Number.isFinite(v) ? v : null : text);
                }
                for (let i = Math.min(1000, Number(r.attrs['table:number-rows-repeated'] || 1)); i > 0; i--) out.push(line);
            }
        };
        walk(table);
        return out;
    };
    // The chart in an object's content, or null when it is something else.
    const readChart = (root) => {
        const node = path(root, 'office:body', 'office:chart', 'chart:chart'), plot = kid(node, 'chart:plot-area');
        if (!plot) return null;
        const P = sheetParts(), styles = new Map(kids(kid(root, 'office:automatic-styles'), 'style:style').map((s) => [s.attrs['style:name'], s])), tables = kids(node, 'table:table'), grid = gridOf(tables[0]);
        const look = (n, kind) => (kid(styles.get(n && n.attrs['chart:style-name']), 'style:' + kind + '-properties') || { attrs: {} }).attrs;
        const range = (address) => {
            if (!address) return null;
            const parts = [...address.matchAll(/(?:\$?((?:'(?:[^']|'')*')|[^.':\s]+))?\.(\$?[A-Za-z]{1,3}\$?\d{1,7})(?=:|\s|$)/g)];
            if (!parts.length) return null;
            const [first] = parts, last = address[first.index + first[0].length] === ':' && parts[1] ? parts[1] : first, name = first[1] === undefined ? LOCAL : first[1][0] === "'" ? first[1].slice(1, -1).replace(/''/g, "'") : first[1];
            const area = P.parseRef((first[2] + ':' + last[2]).replace(/\$/g, ''));
            if (!area) return null;
            if (name !== LOCAL && !(tables[0] && name === tables[0].attrs['table:name'])) return { ref: P.quoteSheet(name) + '!' + P.absolute(area), cells: [], sheet: name, area };
            const cells = [];
            for (let r = area.r0; r <= Math.min(area.r1, grid.length - 1); r++) for (let c = area.c0; c <= Math.min(area.c1, 1000); c++) cells.push(grid[r][c] === undefined || grid[r][c] === '' ? null : grid[r][c]);
            return { ref: '', cells };
        };
        const base = look(plot, 'chart'), kindOf = (value) => {
            const kind = String(value || '').replace(/^chart:/, ''), type = TYPES[kind] || kind;
            return type === 'column' && base['chart:vertical'] === 'true' ? 'bar' : type;
        };
        const type = kindOf(node.attrs['chart:class']), title = (n) => kids(kid(n, 'chart:title'), 'text:p').map(textOf).join('\n'), axes = kids(plot, 'chart:axis'), side = (d) => axes.find((a) => a.attrs['chart:dimension'] === d);
        const labels = range((path(side('x'), 'chart:categories') || { attrs: {} }).attrs['table:cell-range-address']), list = kids(plot, 'chart:series'), out = { type, title: title(node), series: [] };
        let domain = null;
        for (const s of list) {
            const values = range(s.attrs['chart:values-cell-range-address']), named = range(s.attrs['chart:label-cell-address']), g = look(s, 'graphic'), kind = s.attrs['chart:class'] ? kindOf(s.attrs['chart:class']) : type;
            if (!values) continue;
            // Those after the first have its x when they name none.
            domain = range((kid(s, 'chart:domain') || { attrs: {} }).attrs['table:cell-range-address']) || domain;
            const stroked = kind === 'line' || kind === 'scatter' || kind === 'radar', color = fromRgb(g[stroked ? 'svg:stroke-color' : 'draw:fill-color']) || fromRgb(g['draw:fill-color']);
            const one = { name: named && !named.ref ? String(named.cells[0] === null || named.cells[0] === undefined ? '' : named.cells[0]) : '', nameRef: named && named.ref ? named : null, values, categories: type === 'scatter' ? domain : labels };
            if (color) one.color = color.toUpperCase();
            if (kind !== type) one.type = kind;
            out.series.push(one);
        }
        const first = look(list[0], 'chart'), shown = first['chart:data-label-number'] || base['chart:data-label-number'], legend = kid(node, 'chart:legend'), mark = first['chart:symbol-type'] || base['chart:symbol-type'];
        if (base['chart:percentage'] === 'true') out.stacked = 'percent';
        else if (base['chart:stacked'] === 'true') out.stacked = true;
        out.legend = legend ? { start: 'left', top: 'top', bottom: 'bottom' }[legend.attrs['chart:legend-position']] || 'right' : false;
        if (shown === 'percentage') out.labels = 'percent';
        else if (shown && shown !== 'none') out.labels = true;
        if (/spline/.test(base['chart:interpolation'] || '')) out.smooth = true;
        if (type === 'line' && mark && mark !== 'none') out.markers = true;
        if (type === 'scatter' && look(list[0], 'graphic')['draw:stroke'] !== 'none') out.lines = true;
        for (const d of ['x', 'y']) {
            const n = side(d), a = {}, l = look(n, 'chart');
            if (title(n)) a.title = title(n);
            if (l['chart:minimum'] !== undefined && Number.isFinite(Number(l['chart:minimum']))) a.min = Number(l['chart:minimum']);
            if (l['chart:maximum'] !== undefined && Number.isFinite(Number(l['chart:maximum']))) a.max = Number(l['chart:maximum']);
            if (Object.keys(a).length) out[d] = a;
        }
        const wide = pts(node.attrs['svg:width']), high = pts(node.attrs['svg:height']);
        if (wide && high) Object.assign(out, { width: wide / 0.75, height: high / 0.75 });
        return out;
    };
    // One that was read as options with values, which a slide has: null without any.
    const valuesOf = (c) => {
        if (!c.series.length || c.series.some((s) => s.values.ref)) return null;
        const { width, height, ...rest } = c, shared = c.type !== 'scatter' && c.series[0].categories;
        return {
            ...rest, ...(shared ? { categories: shared.cells.map((v) => v === null ? '' : v) } : {}),
            series: c.series.map((s) => ({ name: s.name, values: s.values.cells, ...(!shared && s.categories ? { categories: s.categories.cells } : {}), ...(s.color ? { color: s.color } : {}), ...(s.type ? { type: s.type } : {}) })),
        };
    };

    Object.assign(Odf, { hasChart: (type) => Object.hasOwn(CLASSES, type), chartXml, chartFrame, chartOf, objectOf, readChart, valuesOf });
})();
