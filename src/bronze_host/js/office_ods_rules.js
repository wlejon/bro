// Conditional formats and validation in .ods files, for js/office_ods.js. The formats
// are written as LibreOffice has them, in its own namespace; OpenDocument's way has no
// scales, bars and icons. `tools`: { toOdf(book, formula, row), fromOdf(text) }.

(function () {
    const office = globalThis.__bro_office;
    const P = office.sheetParts;
    const { Odf, esc, el, kids, kid, textOf } = office;
    const { rgb, fromRgb, textAttrs, readText } = Odf;
    const CALCEXT = 'urn:org:documentfoundation:names:experimental:calc:xmlns:calcext:1.0';

    const quote = (s) => '"' + String(s).replace(/"/g, '""') + '"';
    const unquote = (s) => s.slice(1, -1).replace(/""/g, '"');
    const isText = (s) => /^"(?:[^"]|"")*"$/.test(s);
    const sheetName = (name) => /^[A-Za-z_\u0080-\uffff][\w\u0080-\uffff]*$/.test(name) ? name : "'" + name.replace(/'/g, "''") + "'";
    const areasOf = (ref) => ref.split(/\s+/).map((r) => P.parseRef(r)).filter((a) => a);
    const cellAddress = (sheet, r, c) => sheetName(sheet.name) + '.' + P.refName(r, c);
    const serial = (d, book) => d.getTime() / 86400000 + (book.date1904 ? 24107 : 25569);
    // A formula as one of OpenDocument's for the cell it is told from.
    const formula = (tools, book, text, base) => tools.toOdf(book, String(text).replace(/^=/, ''), base.r0);
    const operand = (tools, book, v, base) => v instanceof Date ? String(serial(v, book)) : typeof v === 'string' ? v.startsWith('=') ? formula(tools, book, v, base) : quote(v) : typeof v === 'boolean' ? String(v).toUpperCase() + '()' : String(v);
    // `name(a, b)` at the start of a text: { name, args, rest }, or null.
    const call = (text) => {
        const m = /^\s*([\w-]+)\(/.exec(text);
        if (!m) return null;
        const args = [''];
        let depth = 1, i = m[0].length;
        for (; i < text.length; i++) {
            const c = text[i];
            if (c === '"' || c === "'") {
                const end = /^(["'])(?:(?!\1)[^]|\1\1)*\1/.exec(text.slice(i));
                if (!end) return null;
                args[args.length - 1] += end[0];
                i += end[0].length - 1;
                continue;
            }
            if (c === '(' || c === '[' || c === '{') depth++;
            if ((c === ')' || c === ']' || c === '}') && !--depth) break;
            if (depth === 1 && (c === ',' || c === ';')) args.push('');
            else args[args.length - 1] += c;
        }
        return depth ? null : { name: m[1], args: args.map((a) => a.trim()).filter((a, k, all) => a || all.length > 1), rest: text.slice(i + 1).trim() };
    };
    const SIGN = /^(<=|>=|!=|<>|=|<|>)\s*([^]*)$/;

    // Puts a rule on several ranges: they go in as one, whose first range the formulas are for.
    const put = (sheet, list, ref, add) => {
        const had = sheet[list].length, areas = areasOf(ref);
        if (!areas.length) return;
        try {
            add(P.areaName(areas[0]));
        } catch {
            return;  // one Excel has no words for
        }
        if (areas.length > 1 && sheet[list].length > had) sheet[list].push(sheet[list].pop().replace(/sqref="[^"]*"/, () => 'sqref="' + areas.map(P.areaName).join(' ') + '"'));
    };

    // ---- conditional formats ---------------------------------------------------------------

    const TEXTS = { contains: 'contains-text', notContains: 'not-contains-text', begins: 'begins-with', ends: 'ends-with' };
    const DATES = { today: 'today', yesterday: 'yesterday', tomorrow: 'tomorrow', last7Days: 'last-7-days', thisWeek: 'this-week', lastWeek: 'last-week', nextWeek: 'next-week', thisMonth: 'this-month', lastMonth: 'last-month', nextMonth: 'next-month' };
    const back = (o, v) => Object.keys(o).find((k) => o[k] === v);

    const condition = (rule, base, value, text) => {
        const c = '[.' + P.refName(base.r0, base.c0) + ']', { when } = rule;
        if (rule.formula) return 'formula-is(' + text(rule.formula) + ')';
        if (rule.top || rule.bottom) return (rule.top ? 'top-' : 'bottom-') + (rule.percent ? 'percent' : 'elements') + '(' + (rule.top || rule.bottom) + ')';
        if (rule.average) return rule.average + '-average';
        if (when === 'between' || when === 'notBetween') return (when === 'between' ? 'between(' : 'not-between(') + rule.value.map(value).join(',') + ')';
        if (when in TEXTS) return TEXTS[when] + '(' + quote(rule.value) + ')';
        const fixed = { blank: 'formula-is(LEN(TRIM(' + c + '))=0)', notBlank: 'formula-is(LEN(TRIM(' + c + '))>0)', error: 'is-error', notError: 'is-no-error', duplicate: 'duplicate', unique: 'unique' }[when];
        return fixed || (when === '<>' ? '!=' : when) + value(rule.value);
    };
    // The conditional formats at the end of a table; the looks they give go to `styles`.
    const writeFormats = (sheet, styles, tools) => {
        const book = sheet._book, all = [];
        for (const rule of sheet.highlights) {
            const areas = areasOf(rule.ref);
            if (!areas.length) continue;
            const base = areas[0], value = (v) => operand(tools, book, v, base), text = (f) => formula(tools, book, f, base);
            const place = (v) => {
                const m = /^(-?[\d.]+)(%|p)$/.exec(String(v)), low = v === 'min', formed = typeof v === 'string' && v.startsWith('=');
                return { 'calcext:value': low || v === 'max' ? '0' : m ? m[1] : formed ? text(v) : String(v), 'calcext:type': low ? 'minimum' : v === 'max' ? 'maximum' : m ? m[2] === '%' ? 'percent' : 'percentile' : formed ? 'formula' : 'number' };
            };
            const entries = () => rule.at.map((v) => el('calcext:formatting-entry', place(v)));
            let xml;
            if (rule.scale) xml = el('calcext:color-scale', {}, rule.scale.map((c, i) => el('calcext:color-scale-entry', { ...place(rule.at[i]), 'calcext:color': rgb(c) })));
            else if (rule.bars) xml = el('calcext:data-bar', { 'calcext:max-length': 100, 'calcext:negative-color': '#ff0000', 'calcext:positive-color': rgb(rule.bars), 'calcext:axis-color': '#000000', 'calcext:show-value': rule.only ? 'false' : undefined }, entries());
            else if (rule.icons) xml = el('calcext:icon-set', { 'calcext:icon-set-type': rule.icons, 'calcext:show-value': rule.only ? 'false' : undefined, 'calcext:reverse': rule.reverse ? 'true' : undefined }, entries());
            else {
                const s = rule.style || {}, name = 'Rule' + (styles.length + 1), color = (v) => typeof v === 'string' ? v : undefined;
                styles.push(el('style:style', { 'style:name': name, 'style:family': 'table-cell', 'style:parent-style-name': 'Default' }, el('style:table-cell-properties', { 'fo:background-color': color(s.fill) && rgb(s.fill) })
                    + el('style:text-properties', textAttrs({ bold: s.bold, italic: s.italic, underline: s.underline, strike: s.strike, color: color(s.color) }))));
                xml = rule.date ? el('calcext:date-is', { 'calcext:style': name, 'calcext:date': DATES[rule.date] || 'today' })
                    : el('calcext:condition', { 'calcext:apply-style-name': name, 'calcext:value': condition(rule, base, value, text), 'calcext:base-cell-address': cellAddress(sheet, base.r0, base.c0) });
            }
            all.push(el('calcext:conditional-format', { 'calcext:target-range-address': areas.map((a) => cellAddress(sheet, a.r0, a.c0) + (a.r0 === a.r1 && a.c0 === a.c1 ? '' : ':' + cellAddress(sheet, a.r1, a.c1))).join(' ') }, xml));
        }
        return all.length ? el('calcext:conditional-formats', { 'xmlns:calcext': CALCEXT }, all) : '';
    };

    // An address list as ranges without their sheet, and the cell a formula is told from.
    const rangesOf = (text) => [...String(text || '').matchAll(/(?:(?:'(?:[^']|'')*'|[^\s.':]+)?\.)?(\$?[A-Za-z]{1,3}\$?\d{1,7})(?::(?:(?:'(?:[^']|'')*'|[^\s.':]+)?\.)?(\$?[A-Za-z]{1,3}\$?\d{1,7}))?(?=\s|$)/g)].map((m) => (m[2] ? m[1] + ':' + m[2] : m[1]).replace(/\$/g, '')).join(' ');
    const constant = (f) => isText(f) ? unquote(f) : f !== '' && Number.isFinite(Number(f)) ? Number(f) : /^(TRUE|FALSE)(\(\))?$/i.test(f) ? /^t/i.test(f) : '=' + f;
    // Reads formulas told from one cell for another.
    const mover = (tools, baseText, ref) => {
        const base = P.parseRef(rangesOf(baseText)), [to] = areasOf(ref);
        return (text) => {
            const f = tools.fromOdf(text);
            return base && to && (base.r0 !== to.r0 || base.c0 !== to.c0) ? office.moveFormula(f, to.r0 - base.r0, to.c0 - base.c0) : f;
        };
    };
    const styleOf = (reader, name) => {
        const chain = reader.chain('table-cell', name).filter((s) => s.name !== 'Default'), t = readText(reader.properties(chain, 'text')), fill = fromRgb(reader.properties(chain, 'table-cell')['fo:background-color']), out = {};
        for (const k of ['bold', 'italic', 'underline', 'strike']) if (t[k]) out[k] = true;
        if (t.color) out.color = t.color.toUpperCase();
        if (fill) out.fill = fill.toUpperCase();
        return out;
    };
    const readCondition = (text, f) => {
        const body = text.trim(), sign = SIGN.exec(body), c = sign ? null : call(body), name = c ? c.name : body, args = c ? c.args.map(f) : [];
        if (sign) return { when: sign[1] === '!=' ? '<>' : sign[1], value: constant(f(sign[2])) };
        if (name === 'between' || name === 'not-between') return args.length === 2 ? { when: name === 'between' ? 'between' : 'notBetween', value: args.map(constant) } : null;
        const kind = /^(top|bottom)-(elements|percent)$/.exec(name), text1 = back(TEXTS, name), test = { 'is-error': 'error', 'is-no-error': 'notError', duplicate: 'duplicate', unique: 'unique' }[name];
        if (kind) return { [kind[1]]: Number(args[0]) || 10, ...(kind[2] === 'percent' ? { percent: true } : {}) };
        if (/^(above|below)(-equal)?-average$/.test(name)) return { average: name.slice(0, 5) };
        if (text1) return { when: text1, value: args[0] !== undefined && isText(args[0]) ? unquote(args[0]) : String(args[0]) };
        if (test) return { when: test };
        if (name !== 'formula-is' || !c) return null;
        const whole = f(body.slice(body.indexOf('(') + 1, body.lastIndexOf(')'))), blank = /^LEN\(TRIM\(\$?[A-Z]+\$?\d+\)\)([=>])0$/.exec(whole);
        return blank ? { when: blank[1] === '=' ? 'blank' : 'notBlank' } : { formula: '=' + whole };
    };
    const readFormats = (reader, sheet, node, tools) => {
        for (const n of kids(kid(node, 'calcext:conditional-formats'), 'calcext:conditional-format')) {
            const ref = rangesOf(n.attrs['calcext:target-range-address']);
            for (const e of kids(n)) {
                const a = e.attrs, f = mover(tools, a['calcext:base-cell-address'], ref), entries = kids(e);
                const at = entries.map((x) => {
                    const v = x.attrs['calcext:value'];
                    return { minimum: 'min', 'auto-minimum': 'min', maximum: 'max', 'auto-maximum': 'max', percent: v + '%', percentile: v + 'p', formula: '=' + tools.fromOdf(v || '') }[x.attrs['calcext:type']] || Number(v);
                });
                const color = (v, or) => (fromRgb(v) || or).toUpperCase(), only = a['calcext:show-value'] === 'false' ? { only: true } : {};
                let rule = null;
                if (e.name === 'calcext:color-scale') rule = { scale: entries.map((x) => color(x.attrs['calcext:color'], '#000000')), at };
                else if (e.name === 'calcext:data-bar') rule = { bars: color(a['calcext:positive-color'], '#638EC6'), ...(at.length === 2 ? { at } : {}), ...only };
                else if (e.name === 'calcext:icon-set') rule = { icons: a['calcext:icon-set-type'], at, ...(a['calcext:reverse'] === 'true' ? { reverse: true } : {}), ...only };
                else if (e.name === 'calcext:date-is') rule = { date: back(DATES, a['calcext:date']), style: styleOf(reader, a['calcext:style']) };
                else if (e.name === 'calcext:condition') {
                    rule = readCondition(a['calcext:value'] || '', f);
                    if (rule) rule.style = styleOf(reader, a['calcext:apply-style-name']);
                }
                if (rule) put(sheet, '_rules', ref, (first) => sheet.highlight(first, rule));
            }
        }
    };

    // ---- validation -----------------------------------------------------------------------------

    const KINDS = { whole: 'whole-number', decimal: 'decimal-number', date: 'date', time: 'time' };
    // Those of a workbook: { xml, on }, `on` the ranges of each sheet as [{ r0, c0, r1, c1, name }].
    const writeValidations = (book, tools) => {
        const all = [], on = new Map();
        for (const sheet of book.sheets) {
            const here = [];
            on.set(sheet, here);
            for (const v of sheet.validations) {
                const areas = areasOf(v.ref);
                if (!areas.length) continue;
                const base = areas[0], name = 'val' + (all.length + 1), f = (x) => x instanceof Date ? String(serial(x, book)) : formula(tools, book, x, base);
                let text = '';
                if (v.list !== undefined) text = 'cell-content-is-in-list(' + (Array.isArray(v.list) ? v.list.map(quote).join(';') : f(v.list)) + ')';
                else if (v.formula) text = 'is-true-formula(' + f(v.formula) + ')';
                else if (v.type) {
                    const long = v.type === 'textLength', what = long ? 'cell-content-text-length' : 'cell-content', two = v.min !== undefined && v.max !== undefined, when = v.when || (two ? 'between' : v.min !== undefined ? '>=' : '<='), list = v.when ? [].concat(v.value) : two ? [v.min, v.max] : [v.min !== undefined ? v.min : v.max];
                    text = (long ? '' : 'cell-content-is-' + (KINDS[v.type] || 'decimal-number') + '() and ')
                        + (when === 'between' || when === 'notBetween' ? what + (when === 'between' ? '-is-between(' : '-is-not-between(') + list.map(f).join(',') + ')' : what + '()' + (when === '<>' ? '!=' : when) + f(list[0]));
                }
                const says = (tag, title, body, more) => el('table:' + tag, { ...more, 'table:title': title, 'table:display': 'true' }, String(body || '').split('\n').map((t) => el('text:p', {}, esc(t))));
                all.push(el('table:content-validation', {
                    'table:name': name, 'table:condition': text ? 'of:' + text : undefined, 'table:allow-empty-cell': v.blank === false ? 'false' : 'true', 'table:display-list': v.list === undefined ? undefined : v.dropdown === false ? 'none' : 'unsorted',
                    'table:base-cell-address': cellAddress(sheet, base.r0, base.c0),
                }, [v.prompt && says('help-message', v.title, v.prompt), says('error-message', v.message ? v.title : undefined, v.message, { 'table:message-type': v.severity || 'stop' })]));
                for (const a of areas) here.push({ ...a, name });
            }
        }
        return { xml: all.length ? el('table:content-validations', {}, all) : '', on };
    };
    const readValidation = (n, f, book) => {
        const a = n.attrs, out = {}, help = kid(n, 'table:help-message'), error = kid(n, 'table:error-message'), text = (x) => kids(x, 'text:p').map(textOf).join('\n');
        let body = (a['table:condition'] || '').replace(/^(of|oooc|msoxl):/, '').trim();
        const kind = /^cell-content-is-(whole-number|decimal-number|date|time)\(\)\s*(?:and\s*)?/.exec(body);
        if (kind) body = body.slice(kind[0].length);
        const long = body.startsWith('cell-content-text-length'), type = long ? 'textLength' : kind ? back(KINDS, kind[1]) : 'decimal';
        const value = (x) => {
            const v = constant(f(x));
            return type === 'date' && typeof v === 'number' ? new Date(Math.round((v - (book.date1904 ? 24107 : 25569)) * 86400000)) : v;
        };
        const c = call(body), sign = c && SIGN.exec(c.rest);
        if (!c) {
            if (!kind) return null;
            Object.assign(out, { type, when: '>=', value: -1e300 });  // any of its kind
        } else if (c.name === 'cell-content-is-in-list') out.list = c.args.every(isText) ? c.args.map(unquote) : f(c.args.join(';'));
        else if (c.name === 'is-true-formula') out.formula = '=' + f(body.slice(body.indexOf('(') + 1, body.lastIndexOf(')')));
        else if (/-is-between$/.test(c.name)) Object.assign(out, { type, min: value(c.args[0]), max: value(c.args[1]) });
        else if (/-is-not-between$/.test(c.name)) Object.assign(out, { type, when: 'notBetween', value: c.args.map(value) });
        else if (sign) {
            const v = value(sign[2]);
            Object.assign(out, { type }, sign[1] === '>=' ? { min: v } : sign[1] === '<=' ? { max: v } : { when: sign[1] === '!=' ? '<>' : sign[1], value: v });
        } else return null;
        const shown = (x) => !!x && x.attrs['table:display'] !== 'false', title = (shown(error) && text(error) && error.attrs['table:title']) || (shown(help) && help.attrs['table:title']);
        if (shown(error) && text(error)) out.message = text(error);
        if (shown(help) && text(help)) out.prompt = text(help);
        if (title) out.title = title;
        if (error && /^(warning|information)$/.test(error.attrs['table:message-type'] || '')) out.severity = error.attrs['table:message-type'];
        if (a['table:allow-empty-cell'] === 'false') out.blank = false;
        if (a['table:display-list'] === 'none') out.dropdown = false;
        return out;
    };

    // The cells of a sheet that name validations, gathered as ranges while it is read
    // from the top, each row from the left.
    class Named {
        constructor() { this.all = new Map(); }
        add(name, r, c, rows, columns) {
            if (!this.all.has(name)) this.all.set(name, { run: null, open: new Map(), areas: [] });
            const t = this.all.get(name);
            if (t.run && t.run.r0 === r && t.run.c1 + 1 === c) {
                t.run.c1 += columns;
                return;
            }
            this.close(t);
            t.run = { r0: r, c0: c, r1: Math.min(P.MAX_ROW, r + rows) - 1, c1: c + columns - 1 };
        }
        close(t) {
            const { run } = t;
            if (!run) return;
            const key = run.c0 + ' ' + run.c1, above = t.open.get(key);
            if (above && above.r1 + 1 === run.r0) above.r1 = run.r1;
            else {
                t.areas.push(run);
                t.open.set(key, run);
            }
            t.run = null;
        }
        // Gives the sheet its validations, `body` being the file's office:spreadsheet.
        apply(sheet, body, tools) {
            for (const n of kids(kid(body, 'table:content-validations'), 'table:content-validation')) {
                const t = this.all.get(n.attrs['table:name']);
                if (!t) continue;
                this.close(t);
                const ref = t.areas.map(P.areaName).join(' '), rule = readValidation(n, mover(tools, n.attrs['table:base-cell-address'], ref), sheet._book);
                if (rule) put(sheet, '_validations', ref, (first) => sheet.validate(first, rule));
            }
        }
    }

    office.odsRules = { writeFormats, readFormats, writeValidations, Named };
})();
