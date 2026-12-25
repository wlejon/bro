// Changes to a whole sheet of bro.sheet (docs/sheet-edit-api.js): rows, columns and
// cells put in or taken out, with everything that names them following; charts and
// pictures moved; a workbook's earlier states. The cells and formulas themselves
// move in src/office/sheet_edit.cpp; here is what is around them.

(function () {
    const office = globalThis.__bro_office;
    const P = office.sheetParts;
    const { NS, HEAD, esc, el, kids, kid, path, textOf, serialize } = office;
    const { Sheet, Workbook } = globalThis.bro.sheet;
    const { needRef, parseRef, refName, areaName } = P;
    const EMU = 9525;  // in a pixel

    // ---- where things go -----------------------------------------------------------------
    //
    // A shift: { rows, insert, at, count, from, to }. Rows (or columns) are put in
    // before `at` or taken out from there, of the columns (or rows) `from` to `to`.

    const limit = (s) => s.rows ? P.MAX_ROW : P.MAX_COL;
    const ends = (s, a) => s.rows ? [a.r0, a.r1, a.c0, a.c1] : [a.c0, a.c1, a.r0, a.r1];
    const within = (s, a) => { const [, , lo, hi] = ends(s, a); return lo >= s.from && hi <= s.to; };
    const whole = (s) => s.from === 0 && s.to === (s.rows ? P.MAX_COL : P.MAX_ROW) - 1;
    // What becomes of `a` to `b`; null when none are left.
    const span = (s, a, b) => {
        const last = limit(s) - 1, end = s.at + s.count;
        if ((a === 0 && b === last) || b < s.at) return [a, b];
        if (s.insert) {
            const x = a >= s.at ? a + s.count : a;
            return x > last ? null : [x, Math.min(last, b + s.count)];
        }
        if (a >= s.at && b < end) return null;
        return [a >= end ? a - s.count : Math.min(a, s.at), b >= end ? b - s.count : s.at - 1];
    };
    const moved = (s, a) => {
        if (!within(s, a)) return a;
        const [x, y] = ends(s, a), to = span(s, x, y);
        return !to ? null : s.rows ? { ...a, r0: to[0], r1: to[1] } : { ...a, c0: to[0], c1: to[1] };
    };
    // Whether only some of a range's cells would go along.
    const torn = (s, a) => {
        const [, y, lo, hi] = ends(s, a);
        return y >= s.at && hi >= s.from && lo <= s.to && !within(s, a);
    };
    // Whether the shift falls inside a range rather than before or after it.
    const cuts = (s, a) => {
        const [x, y] = ends(s, a);
        if (torn(s, a)) return true;
        if (!within(s, a) || y < s.at) return false;
        return s.insert ? x < s.at : x < s.at + s.count && !(x >= s.at && y < s.at + s.count);
    };
    const shifted = (s, text, name, own) => office.shiftReferences(text, name, own, s.rows, s.insert, s.at, s.count, s.from, s.to);

    // ---- formulas in a sheet's XML ----------------------------------------------------------

    const parse = (xml) => office.parseXml(xml.replace(/^<[^\s\/>]+/, (m) => m + ' xmlns="' + NS.s + '" xmlns:r="' + NS.r + '"'));
    const plain = (xml) => /&/.test(xml) ? textOf(office.parseXml('<x>' + xml + '</x>')) : xml;
    const inFormulas = (xml, f) => xml
        .replace(/(<formula[12]?(?:\s[^>]*)?>)([^<]*)(<\/formula[12]?>)/g, (m, a, text, b) => a + esc(f(plain(text))) + b)
        .replace(/<cfvo\b[^>]*>/g, (m) => /\stype="formula"/.test(m) ? m.replace(/(\sval=")([^"]*)/, (x, a, text) => a + esc(f(plain(text)))) : m);
    const rangesOf = (sqref) => sqref.split(/\s+/).map((r) => parseRef(r)).filter((a) => a);
    const SQREF = /(\ssqref=")([^"]*)/;
    // The same in an extension: <xm:f> and <xm:sqref>.
    const inExtension = (xml, f) => xml.replace(/(<(?:[\w.-]+:)?f>)([^<]*)(<\/(?:[\w.-]+:)?f>)/g, (m, a, text, b) => a + esc(f(plain(text))) + b);
    const SQREF_IN = /(<(?:[\w.-]+:)?sqref>)([^<]*)/;

    // A conditional format or a validation of the sheet that changes; null when
    // nothing is left of it. Its formulas are as for its first cell, so where that
    // one goes they are put as for the next.
    const ruleMoved = (xml, s, name, sqref = SQREF, inside = inFormulas) => {
        const areas = rangesOf((sqref.exec(xml) || ['', '', ''])[2]), left = areas.filter((a) => moved(s, a));
        if (!left.length) return null;
        const lead = left[0], first = areas[0], start = ends(s, lead)[0];
        const gone = !s.insert && within(s, lead) && start >= s.at && start < s.at + s.count ? s.at + s.count - start : 0;
        const dr = lead.r0 - first.r0 + (s.rows ? gone : 0), dc = lead.c0 - first.c0 + (s.rows ? 0 : gone);
        return inside(xml, (t) => shifted(s, dr || dc ? office.moveFormula(t, dr, dc) : t, name, true))
            .replace(sqref, (m, a) => a + left.map((x) => areaName(moved(s, x))).join(' '));
    };
    const extMoved = (xml, s, name) => P.extRules(xml, 'conditionalFormatting|dataValidation|sparkline|ignoredError|protectedRange', (m) => ruleMoved(m, s, name, SQREF_IN, inExtension) || '');

    // Page breaks, protected ranges and the like, kept as XML.
    const breaksMoved = (xml, s) => {
        const n = parse(xml), seen = new Set(), out = [];
        for (const b of kids(n, 'brk')) {
            let id = Number(b.attrs.id);
            if (id > s.at) id = s.insert ? id + s.count : id - Math.min(id - s.at, s.count);
            if (id <= 0 || id >= limit(s) || seen.has(id)) continue;
            seen.add(id);
            out.push(el('brk', { ...b.attrs, id }));
        }
        return out.length ? el(n.name, { count: out.length, manualBreakCount: out.length }, out) : null;
    };
    const rangedMoved = (xml, s) => {
        const n = parse(xml);
        n.children = kids(n).filter((c) => {
            if (c.attrs.sqref === undefined) return true;
            const left = rangesOf(c.attrs.sqref).map((a) => moved(s, a)).filter((a) => a);
            c.attrs.sqref = left.map(areaName).join(' ');
            return left.length > 0;
        });
        return n.children.length ? serialize(n) : null;
    };
    // Elements that name cells by `ref` or `r`: null when one of them went.
    const namesMoved = (xml, s) => {
        let gone = false;
        const out = xml.replace(/(\s(?:ref|r)=")([^"]+)/g, (m, a, ref) => {
            const at = parseRef(ref), to = at && moved(s, at);
            gone = gone || (!!at && !to);
            return to ? a + areaName(to) : m;
        });
        return gone ? null : out;
    };
    // A list of such, without those whose cells went; null when none are left.
    const listMoved = (name) => (xml, s) => {
        const one = new RegExp('<' + name + '\\b(?:[^>]*/>|[^>]*>[\\s\\S]*?</' + name + '>)', 'g'), out = xml.replace(one, (m) => namesMoved(m, s) || '');
        return new RegExp('<' + name + '[\\s/>]').test(out) ? out : null;
    };
    const filterMoved = (filter, s) => {
        const area = filter && parseRef(filter.xml ? (/\sref="([^"]*)"/.exec(filter.xml) || [])[1] || '' : filter);
        if (!area) return filter;
        const to = moved(s, area);
        if (!to || (s.rows && !s.insert && within(s, area) && area.r0 >= s.at && area.r0 < s.at + s.count)) return null;  // its header went
        if (!filter.xml) return areaName(to);
        const n = parse(filter.xml);
        n.attrs.ref = areaName(to);
        n.children = kids(n, 'filterColumn').filter((c) => {
            const col = area.c0 + Number(c.attrs.colId), at = moved(s, { r0: area.r0, r1: area.r1, c0: col, c1: col });
            if (!at) return false;
            c.attrs.colId = String(at.c0 - to.c0);
            return true;
        });
        return { xml: serialize(n) };
    };

    // ---- tables and pivots --------------------------------------------------------------------

    // A table after a shift: { table, gone: names of its columns, added: places of new ones }.
    const tableMoved = (t, s) => {
        if (torn(s, t.area)) throw new Error("table '" + t.name + "' would come apart; shift whole rows or columns");
        const area = moved(s, t.area), a = t.area;
        if (!area) return { table: null };
        const table = { ...t, area }, end = s.at + s.count, sort = t.sorted && t.sorted.ref === areaName(a) ? namesMoved(t.sorted.xml, s) : null;
        table.sorted = sort ? { ref: areaName(area), xml: sort } : null;
        if (!cuts(s, a)) return { table };
        if (s.rows) {
            if (s.insert) return { table };
            if (t.header && a.r0 >= s.at) throw new Error("table '" + t.name + "' would lose its header");
            if (t.totals && a.r1 < end) {
                table.totals = false;
                table.columns = t.columns.map((c) => ({ ...c, total: undefined, label: undefined, totalFormula: undefined }));
            }
            if (area.r1 - area.r0 + 1 - (t.header ? 1 : 0) - (table.totals ? 1 : 0) < 1) throw new Error("table '" + t.name + "' would have no rows left");
            return { table };
        }
        if (!s.insert) {
            const stays = (c, i) => a.c0 + i < s.at || a.c0 + i >= end;
            table.columns = t.columns.filter(stays);
            return { table, gone: t.columns.filter((c, i) => !stays(c, i)).map((c) => c.name) };
        }
        const names = new Set(t.columns.map((c) => c.name.toLowerCase())), fresh = [];
        for (let k = 1; fresh.length < s.count; k++) if (!names.has('column' + k)) fresh.push({ name: 'Column' + k });
        table.columns = [...t.columns.slice(0, s.at - a.c0), ...fresh, ...t.columns.slice(s.at - a.c0)];
        return { table, added: t.header ? fresh.map((c, i) => ({ r: area.r0, c: s.at + i, name: c.name })) : [] };
    };
    // The pivots of the sheet's file: [{ part, area }], where they are now.
    const through = (sheet, area) => (sheet._shifts || []).reduce((a, s) => a && moved(s, a), area);
    const filePivots = (sheet) => {
        const file = sheet._part && sheet._book._file;
        return !file ? [] : file.rels(sheet._part).filter((r) => r.type === 'pivotTable' && !r.external && file.has(r.target)).map((r) => {
            const root = file.xml(r.target), ref = kid(root, 'location'), area = ref && parseRef(ref.attrs.ref);
            return { part: r.target, name: root.attrs.name, area: area ? through(sheet, area) : null };
        });
    };
    // The slicers and timelines that sift pivots of a sheet of the file: of all, or of those named.
    const sifters = (sheet, names) => {
        const file = sheet._part && sheet._book._file;
        return !file ? [] : file.rels(file.main('save')).filter((r) => /^(slicer|timeline)Cache$/.test(r.type) && !r.external && file.has(r.target)).map((r) => file.xml(r.target))
            .filter((root) => kids(root).filter((n) => /(^|:)pivotTables$/.test(n.name)).flatMap((n) => kids(n)).some((p) => Number(p.attrs.tabId) === sheet._id && (!names || names.includes(p.attrs.name)))).map((root) => root.attrs.name);
    };

    // ---- what names cells from elsewhere ----------------------------------------------------------

    const chartRefs = (o, f) => {
        const g = (v) => typeof v === 'string' ? f(v) : v, out = { ...o };
        if (typeof o.data === 'string') out.data = f(o.data);
        if (o.categories) out.categories = g(o.categories);
        if (o.series) out.series = o.series.map((x) => ({ ...x, values: g(x.values), ...(x.categories ? { categories: g(x.categories) } : {}) }));
        return out;
    };
    const lost = (o) => [o.data, o.categories, ...(o.series || []).flatMap((x) => [x.values, x.categories])].some((v) => typeof v === 'string' && v.includes('#REF!'));
    // A chart that keeps what its ranges had, for when they go.
    const asValues = (sheet, o) => {
        const list = (x) => x && (office.dateKind(x.format || '') === 1 ? x.cells.map((v) => typeof v === 'number' ? new Date(Math.round((v - (sheet._book.date1904 ? 24107 : 25569)) * 86400000)) : v) : x.cells);
        const series = sheet._chartSeries(o).map((x) => ({ name: x.nameRef ? String(x.nameRef.cells[0]) : x.name, color: x.color, values: list(x.values), categories: list(x.categories) || undefined }));
        return { ...o, data: undefined, categories: undefined, series };
    };
    const linkTo = (to, f) => to[0] === '#' ? '#' + f(to.slice(1)) : to;
    // Takes in again what the pivots made from a sheet read there; one that no
    // longer finds its columns stays as the cells it is.
    const settle = (book, changed) => {
        for (const sheet of book.sheets) {
            if (!sheet._pivots) continue;
            sheet._pivots = sheet._pivots.filter((p) => {
                if (p.from.sheet !== changed) return true;
                try {
                    p.read();
                    return true;
                } catch {
                    return false;
                }
            });
        }
    };
    // The next charts, rules, links and pivot sources of every sheet, their references
    // put through `f(text, sheet)`. Answers what sets them, so nothing changes yet.
    const follow = (book, f, except) => {
        const sets = [];
        for (const sheet of book.sheets) {
            const g = (t) => f(t, sheet);
            const charts = sheet._charts.map((o) => {
                const next = chartRefs(o, g);
                return lost(next) ? asValues(sheet, o) : next;
            });
            const rules = sheet === except ? null : sheet._rules.map((x) => inFormulas(x, g)), validations = sheet === except ? null : sheet._validations.map((x) => inFormulas(x, g));
            const ext = sheet === except ? null : sheet._ext.map((x) => inExtension(x, g));
            const links = new Map([...sheet._links].map(([at, to]) => [at, linkTo(to, g)]));
            const sources = (sheet._pivots || []).map((p) => {
                const key = p.options.source ? 'source' : 'data', was = p.options[key];
                return p.from.table ? null : { p, key, to: g(was), was };
            }).filter((x) => x && x.to !== x.was);
            sets.push(() => {
                sheet._charts = charts;
                if (rules) Object.assign(sheet, { _rules: rules, _validations: validations, _ext: ext });
                sheet._links = links;
                for (const x of sources) x.p.options = { ...x.p.options, [x.key]: x.to };
                // One whose source went stays as the cells it is.
                const stale = sources.filter((x) => x.to.includes('#REF!')).map((x) => x.p);
                if (stale.length) sheet._pivots = sheet._pivots.filter((p) => !stale.includes(p));
            });
        }
        return () => { for (const set of sets) set(); };
    };
    // What was done since the file was read, for the references in its own parts.
    const note = (book, entry) => { if (book._file) book._log = [...(book._log || []), entry]; };
    const logged = (book, text) => (book._log || []).reduce((t, e) => e.shift ? shifted(e.shift, t, e.name, false) : office.renameReferences(t, e.from, e.to), text);

    // ---- drawings -----------------------------------------------------------------------------------

    // What the file's drawing has, in order: { i, kind, target, from, to, ext, changed, gone }.
    const anchorsOf = (sheet) => {
        if (sheet._anchors) return sheet._anchors;
        const file = sheet._book._file, part = sheet._part && file.related(sheet._part, 'drawing');
        if (!part) return sheet._anchors = [];
        const rels = new Map(file.rels(part).map((r) => [r.id, r]));
        const corner = (n) => {
            const num = (name) => Number(textOf(kid(n, 'xdr:' + name)) || 0);
            return n && { r: num('row'), dy: num('rowOff'), c: num('col'), dx: num('colOff') };
        };
        return sheet._anchors = kids(file.xml(part)).map((a, i) => {
            const chart = path(a, 'xdr:graphicFrame', 'a:graphic', 'a:graphicData', 'c:chart'), blip = path(a, 'xdr:pic', 'xdr:blipFill', 'a:blip'), ext = kid(a, 'xdr:ext');
            const rel = rels.get(chart ? chart.attrs['r:id'] : blip ? blip.attrs['r:embed'] : ''), good = rel && !rel.external && file.has(rel.target);
            return { i, kind: good ? chart ? 'chart' : 'image' : '', target: good ? rel.target : null, from: corner(kid(a, 'xdr:from')), to: corner(kid(a, 'xdr:to')), ext: ext && { cx: Number(ext.attrs.cx), cy: Number(ext.attrs.cy) } };
        });
    };
    const sheetFormat = (sheet, name, otherwise) => Number((new RegExp('\\s' + name + '="([\\d.]+)"').exec(sheet._kept.get('sheetFormatPr') || '') || [0, otherwise])[1]);
    const columnPixels = (sheet, c) => {
        const o = sheet._cols.get(c) || {};
        return o.hidden ? 0 : Math.trunc((o.width === undefined ? sheetFormat(sheet, 'defaultColWidth', 9.140625) : o.width) * 7 + 0.07);
    };
    const rowPixels = (sheet, r) => {
        const o = r < P.MAX_ROW ? sheet._cells.row(sheet._index, r) : {};
        return o.hidden ? 0 : Math.round((o.height === null || o.height === undefined ? sheetFormat(sheet, 'defaultRowHeight', 15) : o.height) * 96 / 72);
    };
    const sizeOf = (sheet, a) => {
        if (a.ext) return { width: Math.round(a.ext.cx / EMU), height: Math.round(a.ext.cy / EMU) };
        if (!a.to || !a.from) return { width: 0, height: 0 };
        let width = (a.to.dx - a.from.dx) / EMU, height = (a.to.dy - a.from.dy) / EMU;
        for (let c = a.from.c; c < a.to.c; c++) width += columnPixels(sheet, c);
        for (let r = a.from.r; r < a.to.r; r++) height += rowPixels(sheet, r);
        return { width: Math.max(0, Math.round(width)), height: Math.max(0, Math.round(height)) };
    };
    // A drawing goes with the cell its corner is in.
    const cornerMoved = (s, k) => {
        const v = s.rows ? k.r : k.c, cross = s.rows ? k.c : k.r;
        if (v < s.at || cross < s.from || cross > s.to) return k;
        const inGone = !s.insert && v < s.at + s.count, to = s.insert ? Math.min(limit(s) - 1, v + s.count) : inGone ? s.at : v - s.count;
        return s.rows ? { ...k, r: to, dy: inGone ? 0 : k.dy } : { ...k, c: to, dx: inGone ? 0 : k.dx };
    };
    const anchorMoved = (sheet, s, a) => {
        if (a.gone || !a.from) return a;
        const from = cornerMoved(s, a.from);
        if (!a.to) return from === a.from ? a : { ...a, from, changed: true };
        const v = s.rows ? a.to.r : a.to.c, off = s.rows ? a.to.dy : a.to.dx, cross = s.rows ? a.from.c : a.from.r;
        // One that ends just where rows are put in does not grow over them.
        const ends = v === s.at && !off && from === a.from, to = ends || cross < s.from || cross > s.to ? a.to : cornerMoved({ ...s, from: 0, to: Infinity }, a.to);
        if (from === a.from && to === a.to) return a;
        const flat = s.rows ? to.r < from.r || (to.r === from.r && to.dy <= from.dy) : to.c < from.c || (to.c === from.c && to.dx <= from.dx);
        if (!flat) return { ...a, from, to, changed: true };
        const size = sizeOf(sheet, a);
        return { ...a, from, to: null, ext: { cx: size.width * EMU, cy: size.height * EMU }, changed: true };
    };
    const placeMoved = (s, o) => {
        const at = needRef(o.at), k = { r: at.r0, c: at.c0, dx: o.dx || 0, dy: o.dy || 0 }, to = cornerMoved(s, k);
        return to === k ? o : { ...o, at: refName(to.r, to.c), dx: to.dx || undefined, dy: to.dy || undefined };
    };
    // The file's and those added, as one list; `change` answers one's next state, or null.
    const changeDrawn = (sheet, kind, index, change) => {
        const own = kind === 'chart' ? '_charts' : '_images', old = anchorsOf(sheet).filter((a) => a.kind === kind && !a.gone);
        if (!Number.isInteger(index) || index < 0 || index >= old.length + sheet[own].length) throw new RangeError('there is no ' + kind + ' ' + index + '; the sheet has ' + (old.length + sheet[own].length));
        if (index < old.length) {
            const a = old[index], was = { at: a.from ? refName(a.from.r, a.from.c) : 'A1', dx: a.from ? a.from.dx / EMU : 0, dy: a.from ? a.from.dy / EMU : 0, ...sizeOf(sheet, a) }, to = change(was);
            const at = to && needRef(to.at);
            const next = to ? { ...a, from: { r: at.r0, c: at.c0, dx: Math.round((to.dx || 0) * EMU), dy: Math.round((to.dy || 0) * EMU) }, to: null, ext: { cx: Math.round(to.width * EMU), cy: Math.round(to.height * EMU) }, changed: true } : { ...a, gone: true };
            sheet._anchors = anchorsOf(sheet).map((x) => x === a ? next : x);
        } else {
            const o = sheet[own][index - old.length], to = change({ at: o.at, dx: o.dx || 0, dy: o.dy || 0, width: o.width, height: o.height });
            sheet[own] = sheet[own].map((x) => x === o ? to && { ...o, ...to } : x).filter((x) => x);
        }
        return sheet;
    };
    const placed = (options) => (was) => {
        const to = { ...was };
        for (const k in options) {
            if (!(k in was)) throw new TypeError("a place is at, dx, dy, width and height, not '" + k + "'");
            if (options[k] === undefined) continue;
            if (k === 'at') Object.assign(to, { at: refName(needRef(options.at).r0, needRef(options.at).c0), dx: 0, dy: 0 });
            else if (!Number.isFinite(options[k]) || options[k] < 0 || (options[k] === 0 && k.length > 2)) throw new RangeError(k + ' is a number of pixels');
        }
        for (const k of ['dx', 'dy', 'width', 'height']) if (options[k] !== undefined) to[k] = options[k];
        return to;
    };

    // ---- the parts of the file that name cells ----------------------------------------------------------

    const utf8 = new globalThis.TextDecoder();
    const editPart = (pkg, name, f) => {
        const p = pkg.parts.get(name);
        if (!p) return;
        const was = typeof p.data === 'string' ? p.data : utf8.decode(p.data), now = f(was);
        if (now !== was) p.data = now;
    };
    const refMoved = (sheet, ref) => {
        const a = parseRef(ref), to = a && through(sheet, a);
        return a ? to && areaName(to) : ref;
    };
    const noted = (sheet, name) => (xml) => xml.replace(new RegExp('<((?:\\w+:)?' + name + ')(\\s[^>]*?ref=")([^"]+)("[^>]*>)([\\s\\S]*?</\\1>)', 'g'), (m, tag, before, ref, after, rest) => {
        const to = refMoved(sheet, ref);
        return to ? '<' + tag + before + to + after + rest : '';
    });
    // The cells a control on a sheet shows and sets.
    const linked = (book, sheet) => (xml) => xml.replace(/(\sfmla(?:Link|Range|Group)=")([^"]*)/g, (m, a, raw) => {
        const text = plain(raw), at = parseRef(text), to = at && through(sheet, at);
        return a + esc(at ? to ? P.absolute(to) : '#REF!' : logged(book, text));
    });
    // The boxes comments are shown in say their cell and their place by numbers.
    const boxes = (sheet) => (xml) => xml.replace(/<v:shape\b[\s\S]*?<\/v:shape>/g, (shape) => {
        const row = /<x:Row>\s*(\d+)\s*<\/x:Row>/.exec(shape), col = /<x:Column>\s*(\d+)\s*<\/x:Column>/.exec(shape);
        if (!row || !col) return shape;
        const r = Number(row[1]), c = Number(col[1]), to = through(sheet, { r0: r, c0: c, r1: r, c1: c });
        if (!to) return '';
        return shape.replace(row[0], '<x:Row>' + to.r0 + '</x:Row>').replace(col[0], '<x:Column>' + to.c0 + '</x:Column>').replace(/(<x:Anchor>)([^<]*)/, (m, a, list) => {
            const n = list.split(',').map(Number), dr = to.r0 - r, dc = to.c0 - c;
            return n.length === 8 && n.every(Number.isFinite) ? a + n.map((v, i) => i === 0 || i === 4 ? Math.max(0, v + dc) : i === 2 || i === 6 ? Math.max(0, v + dr) : v).join(', ') : m;
        });
    });
    const dropPart = (pkg, from, target) => {
        const list = pkg.relations.get(from);
        if (list) pkg.relations.set(from, list.filter((r) => r.target !== target || r.external));
        for (const r of pkg.relations.get(target) || []) if (!r.external && r.target.startsWith(target.slice(0, target.lastIndexOf('/') + 1))) pkg.parts.delete(r.target);
        pkg.relations.delete(target);
        pkg.parts.delete(target);
    };

    // ---- the methods ---------------------------------------------------------------------------------

    const define = (to, members) => Object.defineProperties(to.prototype, Object.getOwnPropertyDescriptors(members));
    const columnAt = (c) => {
        const n = typeof c === 'number' ? c - 1 : P.colNumber(String(c));
        if (!Number.isInteger(n) || n < 0 || n >= P.MAX_COL || (typeof c !== 'number' && !/^[A-Za-z]{1,3}$/.test(c))) throw new RangeError("'" + c + "' is not a column");
        return n;
    };
    const rowAt = (r) => {
        if (!Number.isInteger(r) || r < 1 || r > P.MAX_ROW) throw new RangeError("'" + r + "' is not a row");
        return r - 1;
    };
    const some = (n) => {
        if (!Number.isInteger(n) || n < 1) throw new RangeError('a count is a whole number from 1');
        return n;
    };
    const { _put, setRows } = Sheet.prototype;
    const NAME = Object.getOwnPropertyDescriptor(Sheet.prototype, 'name');
    const { remove } = Workbook.prototype;

    // Why a text is no formula, as an error with `position`, the place in it from 0.
    const formulaError = (text, where) => {
        const f = office.formulaFault(text);
        if (!f) return null;
        const e = new SyntaxError((where ? where + ': ' : '') + "'" + text + "' is not a formula: " + f.why);
        return Object.assign(e, { reason: f.why, position: f.at, formula: text });
    };

    define(Sheet, {
        _put(r, c, value, formulas) {
            try {
                _put.call(this, r, c, value, formulas);
            } catch (e) {
                const text = typeof value === 'string' ? formulas && value[0] === '=' ? value : null : value && typeof value.formula === 'string' ? value.formula : null;
                throw (text !== null && formulaError(text, refName(r, c))) || e;
            }
        },
        setRows(ref, rows, options) {
            try {
                return setRows.call(this, ref, rows, options);
            } catch (e) {
                for (const row of Array.isArray(rows) ? rows : []) for (const v of row && typeof row === 'object' ? Object.values(row) : []) {
                    const text = typeof v === 'string' && v[0] === '=' ? v : v && typeof v.formula === 'string' ? v.formula : null, bad = text !== null && formulaError(text, '');
                    if (bad) throw bad;
                }
                throw e;
            }
        },
        // What a formula comes to as if it stood in a cell: a value, or rows of them.
        evaluate(text, ref = 'A1') {
            const book = this._book, formula = String(text), now = new Date(), e = formulaError(formula, '');
            if (e) throw e;
            const a = Array.isArray(ref) ? { r0: ref[0] - 1, c0: ref[1] - 1 } : needRef(ref);
            book._calculated();
            return this._cells.evaluate(this._index, a.r0, a.c0, formula, now.getTime() - now.getTimezoneOffset() * 60000);
        },

        insertRows(row, count = 1) { return this._shift({ rows: true, insert: true, at: rowAt(row), count: some(count), from: 0, to: P.MAX_COL - 1 }); },
        deleteRows(row, count = 1) { return this._shift({ rows: true, insert: false, at: rowAt(row), count: some(count), from: 0, to: P.MAX_COL - 1 }); },
        insertColumns(column, count = 1) { return this._shift({ rows: false, insert: true, at: columnAt(column), count: some(count), from: 0, to: P.MAX_ROW - 1 }); },
        deleteColumns(column, count = 1) { return this._shift({ rows: false, insert: false, at: columnAt(column), count: some(count), from: 0, to: P.MAX_ROW - 1 }); },
        insertCells(ref, shift = 'down') {
            if (shift !== 'down' && shift !== 'right') throw new TypeError("insertCells: cells shift 'down' or 'right'");
            return this._band(ref, shift === 'down', true);
        },
        deleteCells(ref, shift = 'up') {
            if (shift !== 'up' && shift !== 'left') throw new TypeError("deleteCells: cells shift 'up' or 'left'");
            return this._band(ref, shift === 'up', false);
        },
        _band(ref, rows, insert) {
            const a = needRef(ref);
            return this._shift(rows ? { rows, insert, at: a.r0, count: a.r1 - a.r0 + 1, from: a.c0, to: a.c1 } : { rows, insert, at: a.c0, count: a.c1 - a.c0 + 1, from: a.r0, to: a.r1 });
        },
        // All that can refuse comes first; from `cells.shift` on everything is set.
        _shift(s) {
            const book = this._book, index = this._index, cells = this._cells, name = this._name, all = whole(s);
            book._calculated();
            const ask = (only) => cells.shift(index, s.rows, s.insert, s.at, s.count, s.from, s.to, only), why = ask(true);
            if (why) throw new RangeError(why);
            for (const m of this._merges) if (torn(s, m)) throw new Error("the merged cells '" + areaName(m) + "' would come apart; shift whole rows or columns, or unmerge them");
            const tables = this._tables.map((t) => ({ t, ...tableMoved(t, s) }));
            const pivots = this._pivots || [], ofFile = filePivots(this);
            for (const p of [...pivots.map((x) => x.drawn), ...ofFile.map((x) => x.area)]) if (p && cuts(s, p)) throw new Error("the pivot table in '" + areaName(p) + "' cannot be taken apart");
            const going = ofFile.filter((p) => p.area && !moved(s, p.area)).map((p) => p.name), sifted = going.length ? sifters(this, going) : [];
            if (sifted.length) throw new Error("the pivot table '" + going[0] + "' would go, and the slicer '" + sifted[0] + "' needs it; hide its rows or columns instead");
            const filter = filterMoved(this._filter, s), rules = this._rules.map((x) => ruleMoved(x, s, name)).filter((x) => x), validations = this._validations.map((x) => ruleMoved(x, s, name)).filter((x) => x);
            const merges = this._merges.map((m) => moved(s, m)).filter((m) => m && (m.r0 !== m.r1 || m.c0 !== m.c1));
            const kept = new Map(this._kept), ext = this._ext.map((x) => extMoved(x, s, name)).filter((x) => x);
            for (const [part, f] of [[s.rows ? 'rowBreaks' : 'colBreaks', all ? breaksMoved : null], ['protectedRanges', rangedMoved], ['ignoredErrors', rangedMoved], ['sortState', namesMoved], ['scenarios', listMoved('scenario')], ['cellWatches', listMoved('cellWatch')]]) {
                if (!f || !kept.has(part)) continue;
                const xml = f(kept.get(part), s);
                if (xml) kept.set(part, xml);
                else kept.delete(part);
            }
            // A pivot table's source has a name over each column, new ones too.
            const heads = [];
            if (s.insert && !s.rows) for (const sheet of book.sheets) for (const p of sheet._pivots || []) {
                if (p.from.sheet !== this || p.from.table || !cuts(s, p.from.area) || p.from.area.r0 < s.from || p.from.area.r0 > s.to) continue;
                const taken = new Set(p.fields.map((f) => f.name.toLowerCase()));
                for (let k = 1, i = 0; i < s.count; k++) if (!taken.has('column' + k)) heads.push({ r: p.from.area.r0, c: s.at + i++, name: 'Column' + k });
            }
            const anchors = anchorsOf(this).map((a) => anchorMoved(this, s, a));
            const others = follow(book, (t, sheet) => shifted(s, t, name, sheet === this), this);

            for (const t of tables) if (!t.table || (t.gone && t.gone.length)) cells.dropTable(t.t.name, t.table ? t.gone : null);
            ask(false);
            others();
            Object.assign(this, { _filter: filter, _rules: rules, _validations: validations, _ext: ext, _merges: merges, _kept: kept, _anchors: anchors, _tables: tables.map((t) => t.table).filter((t) => t) });
            const tips = new Map();
            this._links = new Map([...this._links].map(([ref, to]) => {
                const tip = this._tips.get(ref), a = moved(s, tip ? tip.area : needRef(ref)), name = a && refName(a.r0, a.c0);
                if (a && tip) tips.set(name, { ...tip, area: a });
                return [name, to];
            }).filter(([name]) => name));
            this._tips = tips;
            this._charts = this._charts.map((o) => placeMoved(s, o));
            this._images = this._images.map((o) => placeMoved(s, o));
            this._pivots = pivots.filter((p) => this._pivots.includes(p) && moved(s, p.drawn));
            for (const p of this._pivots) {
                const to = moved(s, p.drawn), dr = to.r0 - p.drawn.r0, dc = to.c0 - p.drawn.c0;
                Object.assign(p, { r: p.r + dr, c: p.c + dc, drawn: to, area: moved(s, p.area) });
            }
            for (const sheet of book.sheets) for (const p of sheet._pivots || []) if (p.from.sheet === this && !p.from.table) p.from = { ...p.from, area: moved(s, p.from.area) || p.from.area };
            if (all && this._frozen) {
                const f = { ...this._frozen }, k = s.rows ? 'r' : 'c';
                if (f[k] > s.at) f[k] = s.insert ? f[k] + s.count : f[k] - Math.min(f[k] - s.at, s.count);
                this._frozen = f.r || f.c ? f : null;
            }
            if (all && !s.rows) {
                const cols = new Map(), like = s.insert && s.at > 0 ? this._cols.get(s.at - 1) : null;
                for (const [c, o] of this._cols) {
                    const to = span(s, c, c);
                    if (to) cols.set(to[0], o);
                }
                for (let i = 0; like && i < s.count; i++) cols.set(s.at + i, { ...like, hidden: undefined });
                this._cols = cols;
            }
            const names = cells.getNames(), good = names.filter((d) => !d.name.startsWith('_xlnm.') || !d.text.includes('#REF!'));
            if (good.length < names.length) cells.setNames(good);  // a print area that went
            if (book._file) this._shifts = [...(this._shifts || []), s];
            note(book, { shift: s, name });
            book._tablesChanged();
            for (const h of [...heads, ...tables.flatMap((t) => t.added || [])]) this._put(h.r, h.c, { text: h.name }, false);
            if (!s.insert) settle(book, this);
            return this;
        },

        // ---- charts and pictures
        get charts() {
            const file = this._book._file, book = this._book;
            const old = anchorsOf(this).filter((a) => a.kind === 'chart' && !a.gone).map((a) => {
                const chart = office.readChart(file.xml(a.target)) || { type: '', title: '', series: [] };
                if (book._log) for (const s of chart.series) for (const k of ['values', 'categories', 'nameRef']) if (s[k]) s[k] = logged(book, s[k]);
                return { at: a.from ? refName(a.from.r, a.from.c) : 'A1', dx: a.from ? a.from.dx / EMU : 0, dy: a.from ? a.from.dy / EMU : 0, ...sizeOf(this, a), ...chart };
            });
            return [...old, ...this._charts.map((o) => {
                const out = {
                    at: o.at, dx: o.dx || 0, dy: o.dy || 0, width: o.width, height: o.height, type: o.type, title: o.title || '',
                    series: this._chartSeries(o).map((s) => ({
                        name: s.nameRef ? String(s.nameRef.cells[0]) : s.name || '', values: s.values.ref, categories: s.categories ? s.categories.ref : '', data: s.values.cells, labels: s.categories ? s.categories.cells : [],
                        ...(s.color ? { color: s.color } : {}), ...(s.values.format ? { format: s.values.format } : {}),
                    })),
                };
                for (const k of ['stacked', 'x', 'y']) if (o[k] !== undefined) out[k] = typeof o[k] === 'string' ? { title: o[k] } : o[k];
                out.legend = o.legend === undefined ? out.series.length > 1 || o.type === 'pie' || o.type === 'doughnut' ? 'right' : false : o.legend === true ? 'right' : o.legend;
                return out;
            })];
        },
        moveChart(index, place) { return changeDrawn(this, 'chart', index, placed(place || {})); },
        removeChart(index) { return changeDrawn(this, 'chart', index, () => null); },
        get images() {
            const file = this._book._file;
            return [
                ...anchorsOf(this).filter((a) => a.kind === 'image' && !a.gone).map((a) => ({ at: refName(a.from ? a.from.r : 0, a.from ? a.from.c : 0), ...sizeOf(this, a), data: file.bytes(a.target) })),
                ...this._images.map((i) => ({ at: i.at, width: i.width, height: i.height, data: office.imageBytes(i.data) })),
            ];
        },
        moveImage(index, place) { return changeDrawn(this, 'image', index, placed(place || {})); },
        removeImage(index) { return changeDrawn(this, 'image', index, () => null); },
        // The file's drawing with what was moved in it and without what was removed.
        _redrawn(pkg, part) {
            const list = (this._anchors || []).filter((a) => a.changed || a.gone);
            if (!list.length) return;
            const tree = this._book._file.tree(part), nodes = kids(tree.root), edits = [];
            for (const a of list) {
                const n = nodes[a.i], tag = tree.cut(n.from, kids(n)[0].from), p = /^<((?:[\w.-]+:)?)/.exec(tag)[1];
                if (a.gone) {
                    edits.push({ from: n.from, to: n.to, xml: '' });
                    if (a.kind === 'chart') dropPart(pkg, part, a.target);
                    continue;
                }
                const corner = (name, k) => '<' + p + name + '><' + p + 'col>' + k.c + '</' + p + 'col><' + p + 'colOff>' + Math.round(k.dx) + '</' + p + 'colOff><' + p + 'row>' + k.r + '</' + p + 'row><' + p + 'rowOff>' + Math.round(k.dy) + '</' + p + 'rowOff></' + p + name + '>';
                if (a.to) {
                    for (const [name, k] of [['from', a.from], ['to', a.to]]) {
                        const at = kid(n, 'xdr:' + name);
                        edits.push({ from: at.from, to: at.to, xml: corner(name, k) });
                    }
                    continue;
                }
                const rest = kids(n).filter((c) => !['xdr:from', 'xdr:to', 'xdr:ext', 'xdr:pos'].includes(c.name)).map((c) => tree.cut(c.from, c.to)).join('');
                const names = (tag.match(/\sxmlns(?::[\w.-]+)?\s*=\s*(?:"[^"]*"|'[^']*')/g) || []).join('');
                edits.push({ from: n.from, to: n.to, xml: '<' + p + 'oneCellAnchor' + names + '>' + corner('from', a.from) + '<' + p + 'ext cx="' + a.ext.cx + '" cy="' + a.ext.cy + '"/>' + rest + '</' + p + 'oneCellAnchor>' });
            }
            pkg.parts.get(part).data = new globalThis.TextEncoder().encode(HEAD + tree.raw(tree.root, edits));
        },
    });
    Object.defineProperty(Sheet.prototype, 'name', {
        ...NAME,
        set(v) {
            const from = this._name;
            NAME.set.call(this, v);
            const to = this._name;
            if (from === to) return;
            follow(this._book, (t) => office.renameReferences(t, from, to))();
            note(this._book, { from, to });
        },
    });

    // ---- a workbook's states ------------------------------------------------------------------------

    const LISTS = ['_merges', '_tables', '_charts', '_images', '_rules', '_validations', '_ext'], MAPS = ['_cols', '_links', '_tips', '_kept'], PLAIN = ['_name', '_frozen', '_filter', '_anchors', '_shifts', 'state'];
    const stateOf = (s) => {
        const out = { _view: { ...s._view }, _pivots: (s._pivots || []).map((p) => [p, { ...p }]) };
        for (const k of LISTS) out[k] = s[k].slice();
        for (const k of MAPS) out[k] = new Map(s[k]);
        for (const k of PLAIN) out[k] = s[k];
        return out;
    };
    const putBack = (s, was) => {
        for (const k of LISTS) s[k] = was[k].slice();
        for (const k of MAPS) s[k] = new Map(was[k]);
        for (const k of PLAIN) s[k] = was[k];
        s._view = { ...was._view };
        s._pivots = was._pivots.map(([p, fields]) => Object.assign(p, fields));
    };
    define(Workbook, {
        // Charts of a sheet that goes keep what they showed.
        remove(which) {
            const s = which instanceof Sheet ? which : this.sheet(which), { name } = s;
            if (this.sheets.length === 1) return remove.call(this, s);
            const [slicer] = sifters(s);
            if (slicer) throw new Error("sheet '" + name + "' has a pivot table that the slicer '" + slicer + "' needs; hide the sheet instead: state = 'hidden'");
            this._calculated();
            const set = follow(this, (t, sheet) => sheet === s ? t : office.renameReferences(t, name, ''), s);
            set();
            remove.call(this, s);
            settle(this, s);
            note(this, { from: name, to: '' });
            return this;
        },
        mark() {
            this._calculated();
            const n = this._cells.mark();
            this._marks = this._marks || [];
            this._marks[n] = { sheets: this.sheets.map((s) => [s, stateOf(s)]), active: this.active, properties: { ...this.properties }, iterate: this.iterate, date1904: this.date1904, log: this._log };
            return n;
        },
        rewind(mark) {
            const was = this._marks && this._marks[mark];
            if (!was) throw new RangeError('rewind: there is no mark ' + mark);
            this._cells.rewind(mark);
            this.sheets.splice(0, this.sheets.length, ...was.sheets.map(([s]) => s));
            for (const [s, state] of was.sheets) putBack(s, state);
            Object.assign(this, { active: was.active, properties: { ...was.properties }, iterate: was.iterate, date1904: was.date1904, _log: was.log, _dates: false, _stale: false });
            this._runs = (this._runs || 0) + 1;
            return this;
        },
        // Before a workbook from a file is written: its charts, comments and pivots
        // name the cells where they are now.
        _moveParts(pkg) {
            const file = this._file, log = this._log || [];
            if (!file || !log.length) return;
            for (const [name, part] of pkg.parts) {
                if (!file.has(name)) continue;
                if (/chart(ex)?\+xml$/.test(part.type)) editPart(pkg, name, (x) => x.replace(/(<(?:\w+:)?f(?:\s[^>]*)?>)([^<]*)(<\/(?:\w+:)?f>)/g, (m, a, text, b) => a + esc(logged(this, plain(text))) + b));
                else if (part.type.endsWith('pivotCacheDefinition+xml')) editPart(pkg, name, (x) => x.replace(/<((?:\w+:)?worksheetSource)\b([^>]*)>/, (m, tag, attrs) => {
                    const ref = /\sref="([^"]*)"/.exec(attrs), on = /\ssheet="([^"]*)"/.exec(attrs);
                    if (!ref || !on) return m;
                    const now = logged(this, P.quoteSheet(plain(on[1])) + '!' + ref[1]), cut = now.lastIndexOf('!'), sheet = now.slice(0, cut);
                    if (now.includes('#REF!')) return m;
                    return '<' + tag + attrs.replace(ref[0], ' ref="' + now.slice(cut + 1) + '"').replace(on[0], ' sheet="' + esc(sheet[0] === "'" ? sheet.slice(1, -1).replace(/''/g, "'") : sheet) + '"') + '>';
                }));
            }
            this.sheets.forEach((s, i) => {
                if (!s._part) return;
                for (const r of file.rels(s._part)) if (r.type === 'ctrlProp') editPart(pkg, r.target, linked(this, s));
                if (!(s._shifts || []).length) return;
                for (const r of file.rels(s._part)) {
                    if (r.external || !file.has(r.target)) continue;
                    if (r.type === 'comments') editPart(pkg, r.target, noted(s, 'comment'));
                    else if (r.type === 'threadedComment') editPart(pkg, r.target, noted(s, 'threadedComment'));
                    else if (r.type === 'vmlDrawing') editPart(pkg, r.target, boxes(s));
                }
                for (const p of filePivots(s)) {
                    if (p.area) editPart(pkg, p.part, (x) => x.replace(/(<(?:\w+:)?location\b[^>]*?\sref=")[^"]*/, (m, a) => a + areaName(p.area)));
                    else dropPart(pkg, 'xl/worksheets/sheet' + (i + 1) + '.xml', p.part);
                }
            });
        },
    });

    // The pivots of a file, where they are now and with the sources they have now.
    const PIVOTS = Object.getOwnPropertyDescriptor(Sheet.prototype, 'pivots');
    Object.defineProperty(Sheet.prototype, 'pivots', {
        ...PIVOTS,
        get() {
            const own = (this._pivots || []).length, all = PIVOTS.get.call(this), old = all.slice(0, all.length - own);
            return [...old.map((p) => {
                const area = parseRef(p.range), to = area && through(this, area);
                return to ? { ...p, range: areaName(to), source: p.source.includes('!') ? logged(this._book, p.source) : p.source } : null;
            }).filter((p) => p), ...all.slice(all.length - own)];
        },
    });
})();
