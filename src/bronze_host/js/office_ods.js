// OpenDocument spreadsheets (.ods) for bro.sheet.

(function () {
    const office = globalThis.__bro_office;
    const Odf = office.Odf, P = office.sheetParts;
    const { esc, el, kids, kid, textOf } = office;
    const { pt, pts, rgb, fromRgb, textAttrs, readText, clean, spaces } = Odf;
    const { Workbook } = globalThis.bro.sheet;
    const CHAR = 5.25;  // a column's width of one, in points

    // ---- formulas --------------------------------------------------------------------------

    // Functions OpenFormula has under Microsoft's name.
    const MS = new Set(['CONCAT', 'TEXTJOIN', 'IFS', 'SWITCH', 'MAXIFS', 'MINIFS', 'XLOOKUP', 'XMATCH', 'FILTER', 'SORT', 'SORTBY', 'UNIQUE', 'SEQUENCE', 'RANDARRAY', 'LET', 'LAMBDA', 'CHOOSECOLS', 'CHOOSEROWS', 'DROP', 'TAKE', 'EXPAND', 'HSTACK', 'VSTACK', 'TOCOL', 'TOROW', 'WRAPCOLS', 'WRAPROWS', 'TEXTAFTER', 'TEXTBEFORE', 'TEXTSPLIT', 'ENCODEURL', 'GROUPBY', 'PIVOTBY', 'PERCENTOF']);
    const CELL = '\\$?[A-Za-z]{1,3}\\$?\\d{1,7}', SPAN = CELL + '(?::' + CELL + ')?|\\$?[A-Za-z]{1,3}:\\$?[A-Za-z]{1,3}|\\$?\\d{1,7}:\\$?\\d{1,7}';
    const TOKENS = new RegExp([
        '("(?:[^"]|"")*")', "((?:'(?:[^']|'')+'|[A-Za-z_\\u0080-\\uffff][\\w.\\u0080-\\uffff]*(?::[A-Za-z_\\u0080-\\uffff][\\w.\\u0080-\\uffff]*)?)!(?:#REF!|" + SPAN + '))(?![\\w.(])',
        '([A-Za-z_\\\\\\u0080-\\uffff][\\w.\\\\\\u0080-\\uffff]*)(\\[(?:[^\\[\\]]|\\[(?:[^\\[\\]\']|\'.)*\\])*\\])', '(' + SPAN + ')(?![\\w.(!])', '([A-Za-z_\\\\\\u0080-\\uffff][\\w.\\\\\\u0080-\\uffff]*)(\\s*\\()?', '(#(?:NULL!|DIV/0!|VALUE!|REF!|NAME\\?|NUM!|N/A))', '([(){},;])', '(\\d[\\d.]*(?:[Ee][+-]?\\d+)?|\\s+|[^])',
    ].join('|'), 'g');

    // A table's area named as Sales[price], from a cell of `row`, as sheet and area.
    const tableArea = (book, name, inner, row) => {
        for (const sheet of book.sheets) for (const t of sheet._tables) {
            if (t.name.toLowerCase() !== name.toLowerCase()) continue;
            const a = { ...t.area }, first = a.r0 + (t.header ? 1 : 0), last = a.r1 - (t.totals ? 1 : 0), text = inner.slice(1, -1).trim();
            const items = [...text.matchAll(/#(All|Data|Headers|Totals|This Row)/gi)].map((m) => m[1].toLowerCase()), here = text.startsWith('@') || items.includes('this row');
            const names = text.replace(/\[?#(All|Data|Headers|Totals|This Row)\]?/gi, '').replace(/^@/, '').split(/[,:]/).map((s) => s.trim().replace(/^\[|\]$/g, '').replace(/'(.)/g, '$1')).filter((s) => s);
            const columns = names.map((n) => t.columns.findIndex((c) => c.name.toLowerCase() === n.toLowerCase()));
            if (columns.includes(-1)) return null;
            if (columns.length) [a.c0, a.c1] = [t.area.c0 + Math.min(...columns), t.area.c0 + Math.max(...columns)];
            if (here) a.r0 = a.r1 = row;
            else if (!items.includes('all')) [a.r0, a.r1] = [items.includes('headers') ? t.area.r0 : items.includes('totals') && !items.includes('data') ? t.area.r1 : first, items.includes('totals') ? t.area.r1 : items.includes('headers') && !items.includes('data') ? t.area.r0 : last];
            return { sheet, area: a };
        }
        return null;
    };
    const quoted = (name) => /^[A-Za-z_\u0080-\uffff][\w\u0080-\uffff]*$/.test(name) ? name : "'" + name.replace(/'/g, "''") + "'";
    const toOdf = (book, formula, row) => {
        const open = [];  // for each bracket: '(' of a function, 'u' of none, '{'
        const span = (ref) => ref.split(':').map((r) => '.' + r).join(':');
        return formula.replace(/^=/, '').replace(TOKENS, (all, string, away, table, inner, ref, name, call, error, mark) => {
            if (string || error) return all;
            if (away) {
                const at = away.lastIndexOf('!', away.endsWith('#REF!') ? away.length - 6 : away.length), to = away.slice(at + 1);
                const sheets = away[0] === "'" ? away.slice(1, at - 1).replace(/''/g, "'").split(':') : away.slice(0, at).split(':');
                if (to === '#REF!') return to;
                const [a, b] = to.split(':');
                return '[$' + quoted(sheets[0]) + '.' + a + (b || sheets[1] ? ':' + (sheets[1] ? '$' + quoted(sheets[1]) : '') + '.' + (b || a) : '') + ']';
            }
            if (table) {
                const found = tableArea(book, table, inner, row);
                return found ? '[$' + quoted(found.sheet.name) + '.' + P.absolute(found.area).split(':').join(':.') + ']' : '#REF!';
            }
            if (ref) return '[' + span(ref) + ']';
            if (name) {
                if (!call) return /^(TRUE|FALSE)$/i.test(name) ? name.toUpperCase() + '()' : name;
                open.push('(');
                const upper = name.toUpperCase();
                return (MS.has(upper) || (upper.includes('.') && upper !== 'ERROR.TYPE') ? 'COM.MICROSOFT.' : '') + name + '(';
            }
            if (mark === '(' || mark === '{') open.push(mark === '(' ? 'u' : '{');
            else if (mark === ')' || mark === '}') open.pop();
            else if (mark === ',') return open.length && open[open.length - 1] !== 'u' ? ';' : '~';
            else if (mark === ';') return '|';
            return all;
        });
    };
    const fromOdf = (text) => {
        const body = text.replace(/^(of|oooc|msoxl):/, '').replace(/^=/, '');
        let depth = 0;
        return body.replace(/("(?:[^"]|"")*"|#(?:NULL!|DIV\/0!|VALUE!|REF!|NAME\?|NUM!|N\/A))|\[((?:'(?:[^']|'')*'|[^\]'])*)\]|(COM\.MICROSOFT\.|ORG\.(?:OPENOFFICE|LIBREOFFICE)\.)|([{};|~!\\])/g, (all, string, ref, prefix, mark) => {
            if (string) return all;
            if (prefix) return '';
            if (ref !== undefined) {
                const parts = [];
                const one = /(?:\$?((?:'(?:[^']|'')*')|[^.'#:]+))?\.(#REF!|\$?[A-Za-z]{0,3}\$?\d{0,7})(?::|$)/y;
                for (let m; one.lastIndex < ref.length && (m = one.exec(ref));) parts.push([m[1] && m[1][0] === "'" ? m[1].slice(1, -1).replace(/''/g, "'") : m[1], m[2]]);
                if (!parts.length || parts.some((p) => !p[1] || p[1] === '#REF!') || /#REF!|^'file:/.test(ref)) return '#REF!';
                const [a, b] = parts, sheets = a[0] === undefined ? '' : b && b[0] !== undefined && b[0] !== a[0] ? (P.quoteSheet(a[0]) === a[0] && P.quoteSheet(b[0]) === b[0] ? a[0] + ':' + b[0] : "'" + (a[0] + ':' + b[0]).replace(/'/g, "''") + "'") + '!' : P.quoteSheet(a[0]) + '!';
                return sheets + a[1] + (b ? ':' + b[1] : '');
            }
            if (mark === '{') depth++;
            if (mark === '}') depth--;
            return mark === ';' ? ',' : mark === '|' ? ';' : mark === '~' ? ',' : mark === '!' ? ' ' : mark === '\\' && depth ? ',' : mark;
        });
    };

    // ---- number formats ------------------------------------------------------------------------

    const DATES = { yyyy: ['year', 'long'], yy: ['year'], mmmm: ['month', 'long', true], mmm: ['month', '', true], mm: ['month', 'long'], m: ['month'], dddd: ['day-of-week', 'long'], ddd: ['day-of-week'], dd: ['day', 'long'], d: ['day'], hh: ['hours', 'long'], h: ['hours'], ss: ['seconds', 'long'], s: ['seconds'] };
    const sectionsOf = (code) => {
        const out = [''];
        for (const m of code.matchAll(/"[^"]*"|\\.|\[[^\]]*\]|[^]/g)) {
            if (m[0] === ';') out.push('');
            else out[out.length - 1] += m[0];
        }
        return out;
    };
    // One section of an Excel format as the inside of a data style: [kind, inner].
    const section = (code) => {
        const parts = [...code.matchAll(/("[^"]*")|\\([^])|_[^]|\*[^]|(\[[^\]]*\])|(AM\/PM|A\/P)|(y+|m+|d+|h+|s+(?:\.0+)?)|([#0?][#0?,]*(?:\.[#0?]*)?(?:E[+-]0+)?|\.0+)|(General)|(@)|(%)|([^])/gi)].map((m) => ({ text: m[1] ? m[1].slice(1, -1) : m[2], bracket: m[3], half: m[4], date: m[5], digits: m[6], general: m[7], at: m[8], percent: m[9], other: m[10] }));
        const dated = parts.some((p) => p.date || p.half), kind = dated ? (parts.some((p) => p.date && /^[yd]/i.test(p.date) || (p.date && /^mmm/i.test(p.date))) || !parts.some((p) => /^(\[[hms]|[hs])/i.test(p.date || p.bracket || '')) ? 'date' : 'time') : parts.some((p) => p.percent) ? 'percentage' : parts.some((p) => p.at) ? 'text' : 'number';
        const ratio = !dated && /([?#0]+)\/([?#0]+|\d+)/.exec(code);
        if (ratio) return ['number', el('number:fraction', { 'number:min-integer-digits': '0', 'number:min-numerator-digits': ratio[1].length, 'number:min-denominator-digits': /^\d*[1-9]/.test(ratio[2]) ? undefined : ratio[2].length, 'number:denominator-value': /^\d*[1-9]/.test(ratio[2]) ? ratio[2] : undefined }), false];
        let out = '', text = '', truncate = true;
        const flush = () => {
            if (text) out += '<number:text>' + esc(text) + '</number:text>';
            text = '';
        };
        parts.forEach((p, i) => {
            if (p.text !== undefined) text += p.text;
            else if (p.bracket) {
                const money = /^\[\$([^-\]]*)/.exec(p.bracket);
                if (money) text += money[1];
                if (/^\[[hms]+\]$/i.test(p.bracket)) {
                    flush();
                    truncate = false;
                    out += el('number:' + { h: 'hours', m: 'minutes', s: 'seconds' }[p.bracket[1].toLowerCase()], { 'number:style': p.bracket.length > 3 ? 'long' : undefined });
                }
            } else if (p.half) {
                flush();
                out += '<number:am-pm/>';
            } else if (p.date) {
                flush();
                const [whole, fraction] = p.date.toLowerCase().split('.'), near = (from, step) => {
                    for (let k = i + step; parts[k]; k += step) if (parts[k].date || parts[k].bracket) return (parts[k].date || parts[k].bracket.slice(1)).toLowerCase()[0];
                    return '';
                };
                const minutes = /^mm?$/.test(whole) && (near(i, -1) === 'h' || near(i, 1) === 's'), d = minutes ? ['minutes', whole.length > 1 ? 'long' : ''] : DATES[whole] || DATES[whole.replace(/^(y)+$/, 'yyyy').replace(/^(d)+$/, 'dddd').replace(/^m+$/, 'mmmm').replace(/^h+$/, 'hh').replace(/^s+$/, 'ss')];
                out += el('number:' + d[0], { 'number:style': d[1] || undefined, 'number:textual': d[2] ? 'true' : undefined, 'number:decimal-places': fraction ? fraction.length : undefined });
            } else if (p.digits) {
                flush();
                const [whole, power] = p.digits.split(/E[+-]/i), [left, right = ''] = whole.split('.'), scale = /,+$/.exec(left);
                const attrs = { 'number:min-integer-digits': String((left.match(/0/g) || []).length), 'number:decimal-places': String(right.length), 'number:min-decimal-places': String((right.match(/0/g) || []).length) };
                if (power) out += el('number:scientific-number', { ...attrs, 'number:min-exponent-digits': power.length });
                else out += el('number:number', { ...attrs, 'number:grouping': /,[#0?]/.test(left) ? 'true' : undefined, 'number:display-factor': scale ? String(1000 ** scale[0].length) : undefined });
            } else if (p.general) {
                flush();
                out += '<number:number number:min-integer-digits="1"/>';
            } else if (p.at) {
                flush();
                out += '<number:text-content/>';
            } else if (p.percent) text += '%';
            else if (p.other) text += p.other;
        });
        flush();
        return [kind, out, !truncate];
    };
    // Adds an Excel format to a writer's styles, and answers its name.
    const dataStyle = (w, code) => {
        w.formats = w.formats || new Map();
        if (w.formats.has(code)) return w.formats.get(code);
        const name = 'N' + (100 + w.formats.size * 5), all = sectionsOf(code).slice(0, 4), tags = { date: 'date-style', time: 'time-style', percentage: 'percentage-style', text: 'text-style', number: 'number-style' };
        w.formats.set(code, name);
        const colour = (s) => {
            const c = /\[(black|blue|cyan|green|magenta|red|white|yellow)\]/i.exec(s);
            return c ? el('style:text-properties', { 'fo:color': rgb(c[1]) }) : '';
        };
        const conditions = all.map((s, i) => (/\[([<>=]+-?[\d.]+)\]/.exec(s) || [])[1] || (all.length > 2 ? ['>0', '<0', '=0'][i] : ['>=0', '<0'][i]));
        const last = Math.min(all.length, 3) - 1;
        const one = (s, own, maps) => {
            const [kind, inner, running] = section(s);
            return el('number:' + tags[kind], { 'style:name': own, 'style:volatile': own === name ? undefined : 'true', 'number:truncate-on-overflow': running ? 'false' : undefined }, colour(s) + inner + maps);
        };
        // The last section is the style, and those before it stand under conditions.
        let maps = '';
        for (let i = 0; i < last; i++) {
            w.list.push(one(all[i], name + 'P' + i, ''));
            maps += el('style:map', { 'style:condition': 'value()' + conditions[i], 'style:apply-style-name': name + 'P' + i });
        }
        w.list.push(one(all[Math.max(0, last)], name, maps));
        return name;
    };
    // As many places as a format shows.
    const places = (said, without = 0) => Math.min(30, Math.max(0, Math.floor(Number(said || without)) || 0));
    const excelFormat = (reader, name, inside) => {
        const n = reader.formats.get(name);
        if (!n) return '';
        const PARTS = { year: ['yy', 'yyyy'], day: ['d', 'dd'], 'day-of-week': ['ddd', 'dddd'], hours: ['h', 'hh'], minutes: ['m', 'mm'], seconds: ['s', 'ss'] };
        const running = n.attrs['number:truncate-on-overflow'] === 'false';
        let out = '', before = '', took = false;
        for (const c of kids(n)) {
            const a = c.attrs, long = a['number:style'] === 'long', what = c.name.slice(7);
            if (c.name === 'number:text') {
                const t = textOf(c);
                out += /^[\s$+\-\/():!^&'~{}<>=%.,]*$/.test(t) ? t : '"' + t.replace(/"/g, '') + '"';
            } else if (what === 'number' || what === 'scientific-number') {
                const digits = places(a['number:min-integer-digits']), after = places(a['number:decimal-places']), least = a['number:min-decimal-places'] === undefined ? after : places(a['number:min-decimal-places']), factor = Number(a['number:display-factor'] || 1);
                if (a['number:decimal-places'] === undefined && digits <= 1 && a['number:grouping'] !== 'true' && what === 'number') {
                    out += 'General';
                    continue;
                }
                const left = a['number:grouping'] === 'true' ? '#,' + '#'.repeat(Math.max(0, 3 - digits)) + '0'.repeat(digits) : '0'.repeat(digits) || '#';
                out += left + (after ? '.' + '0'.repeat(least) + '#'.repeat(Math.max(0, after - least)) : '') + ','.repeat(factor > 1 ? Math.min(9, Math.round(Math.log10(factor) / 3)) : 0) + (what === 'number' ? '' : 'E+' + '0'.repeat(places(a['number:min-exponent-digits'], 2)));
            } else if (what === 'fraction') out += '# ' + '?'.repeat(places(a['number:min-numerator-digits'], 1)) + '/' + (a['number:denominator-value'] || '?'.repeat(places(a['number:min-denominator-digits'], 1)));
            else if (what === 'currency-symbol') out += /^[$\u20ac\u00a3\u00a5]$/.test(textOf(c)) ? textOf(c) : '"' + textOf(c) + '"';
            else if (what === 'month') out += a['number:textual'] === 'true' ? (long ? 'mmmm' : 'mmm') : long ? 'mm' : 'm';
            else if (what === 'am-pm') out += 'AM/PM';
            else if (what === 'text-content') out += '@';
            else if (PARTS[what]) {
                const p = PARTS[what][long ? 1 : 0] + (places(a['number:decimal-places']) ? '.' + '0'.repeat(places(a['number:decimal-places'])) : '');
                out += running && !took ? '[' + p + ']' : p;
                took = true;
            } else if (c.name === 'style:map' && !inside) {
                const m = /value\(\)\s*([<>=!]+)\s*(-?[\d.]+)/.exec(a['style:condition'] || '');
                if (m) before += (/^(>=?|<)$/.test(m[1]) && m[2] === '0' ? '' : '[' + m[1].replace('!=', '<>') + m[2] + ']') + excelFormat(reader, a['style:apply-style-name'], true) + ';';
            }
        }
        const colour = (kid(n, 'style:text-properties') || { attrs: {} }).attrs['fo:color'], named = { '#ff0000': 'Red', '#0000ff': 'Blue', '#008000': 'Green', '#00ff00': 'Green' }[colour];
        return before + (named && /[0#@?]/.test(out) ? '[' + named + ']' : '') + out;
    };

    // ---- writing -------------------------------------------------------------------------------

    const LINES = { thin: '0.75pt solid', medium: '1.75pt solid', thick: '2.5pt solid', dashed: '0.75pt dashed', dotted: '0.75pt dotted', double: '2.5pt double', hair: '0.25pt solid', mediumDashed: '1.75pt dashed' };
    const flat = (c) => typeof c === 'string' ? rgb(c) : '#000000';
    const cellStyle = (w, s) => {
        const border = {};
        for (const side in s.border || {}) border['fo:border-' + side] = (LINES[s.border[side].style] || '0.75pt solid') + ' ' + flat(s.border[side].color);
        const plain = { ...s, color: typeof s.color === 'string' ? s.color : undefined };
        return w.auto('table-cell', el('style:table-cell-properties', {
            'fo:background-color': typeof s.fill === 'string' ? rgb(s.fill) : undefined, ...border, 'fo:wrap-option': s.wrap ? 'wrap' : undefined, 'style:vertical-align': s.valign && /^(top|middle|bottom)$/.test(s.valign) ? s.valign : undefined,
            'style:rotation-angle': s.rotate ? String(s.rotate > 90 ? 450 - s.rotate : (s.rotate + 360) % 360) : undefined, 'style:shrink-to-fit': s.shrink ? 'true' : undefined, 'style:text-align-source': s.align ? 'fix' : undefined, 'style:cell-protect': s.locked === false ? 'none' : s.hidden ? 'formula-hidden' : undefined,
        }) + el('style:paragraph-properties', { 'fo:text-align': s.align ? { left: 'start', right: 'end', center: 'center', justify: 'justify' }[s.align] || 'start' : undefined, 'fo:margin-left': s.indent ? pt(s.indent * 10) : undefined }) + el('style:text-properties', textAttrs(plain)),
        { 'style:parent-style-name': 'Default', 'style:data-style-name': s.format ? dataStyle(w, s.format) : undefined });
    };
    const time = (days) => {
        const t = Math.round(days * 86400), two = (n) => String(n).padStart(2, '0');
        return 'PT' + two(Math.floor(t / 3600)) + 'H' + two(Math.floor(t / 60) % 60) + 'M' + two(t % 60) + 'S';
    };
    const TOOLS = { toOdf, fromOdf };
    const chartAddress = (book, ref) => {
        const m = /^(?:'((?:[^']|'')+)'|([^'!]+))!(.+)$/.exec(ref || ''), name = m && (m[1] ? m[1].replace(/''/g, "'") : m[2]), a = m && P.parseRef(m[3]);
        return a && book.has(name) ? P.absolute(a).split(':').map((x) => quoted(name) + '.' + x).join(':') : null;
    };
    // A sheet's charts, those of its file first, as js/office_odf_chart.js takes them.
    const chartsOf = (sheet) => {
        const drawn = sheet.charts, range = (ref, cells, format) => ({ ref: ref || '', cells, format });
        const old = drawn.slice(0, drawn.length - sheet._charts.length).map((c) => ({
            ...c, series: c.series.map((s) => ({ name: s.name, nameRef: s.nameRef ? range(s.nameRef, [s.name]) : null, color: s.color, type: s.type, values: range(s.values, s.data, s.format), categories: s.labels.length ? range(s.categories, s.labels) : null })),
        }));
        // A name that stands above its values is that cell.
        const named = (s) => {
            if (s.nameRef || !s.name || !s.values.ref) return s;
            const { sheet: on, area: a } = sheet._chartRange(s.values.ref);
            return a.c0 === a.c1 && a.r0 > 0 && on._cells.get(on._index, a.r0 - 1, a.c0) === s.name ? { ...s, nameRef: sheet._chartCells(on, { ...a, r0: a.r0 - 1, r1: a.r0 - 1 }) } : s;
        };
        return [...old, ...sheet._charts.map((o) => ({ ...o, series: sheet._chartSeries(o).map(named) }))].filter((c) => Odf.hasChart(c.type));
    };
    // `checks`: the ranges of its cells that are under a validation.
    const writeSheet = (w, sheet, looks, checks, ruleStyles) => {
        const book = sheet._book, cells = book._cells, index = sheet._index, used = cells.used(index), attrs = { 'table:name': sheet.name };
        const ends = [used ? used[2] : 0, used ? used[3] : 0], merged = new Map(), covered = new Set();
        for (const m of sheet._merges) {
            merged.set(m.r0 + ' ' + m.c0, m);
            if ((m.r1 - m.r0 + 1) * (m.c1 - m.c0 + 1) <= 1e6) for (let r = m.r0; r <= m.r1; r++) for (let c = m.c0; c <= m.c1; c++) if (r !== m.r0 || c !== m.c0) covered.add(r + ' ' + c);
            ends[0] = Math.max(ends[0], m.r1);
            ends[1] = Math.max(ends[1], m.c1);
        }
        for (const ref of sheet._links.keys()) {
            const a = P.parseRef(ref);
            [ends[0], ends[1]] = [Math.max(ends[0], a.r0), Math.max(ends[1], a.c0)];
        }
        for (const v of checks) ends[1] = Math.max(ends[1], Math.min(v.c1, 1023));
        const checked = (r, c) => (checks.find((v) => r >= v.r0 && r <= v.r1 && c >= v.c0 && c <= v.c1) || {}).name;
        const width = Math.min(P.MAX_COL, Math.max(ends[1], ...[...sheet._cols.keys()].filter((c) => c < P.MAX_COL)) + 1), look = (id) => {
            if (!looks.has(id)) looks.set(id, id ? cellStyle(w, book._styles.get(id)) : undefined);
            return looks.get(id);
        };
        // Equal neighbours are one element with a count.
        const repeat = (list, count) => {
            let out = '';
            for (let i = 0; i < list.length;) {
                let n = 1;
                while (i + n < list.length && list[i + n] === list[i] && !/ table:(formula|number-\w+-spanned)=/.test(list[i])) n++;
                out += n > 1 ? list[i].replace(/^<[\w:-]+/, (tag) => tag + ' ' + count + '="' + n + '"') : list[i];
                i += n;
            }
            return out;
        };
        const columns = Array.from({ length: width }, (_, c) => {
            const col = sheet._cols.get(c) || {};
            return el('table:table-column', { 'table:style-name': col.width === undefined ? undefined : w.auto('table-column', el('style:table-column-properties', { 'style:column-width': pt(col.width * CHAR) })), 'table:visibility': col.hidden ? 'collapse' : undefined, 'table:default-cell-style-name': col.style ? look(col.style) : undefined });
        });
        const lines = [];
        for (let r = 0; r <= ends[0]; r++) {
            const values = cells.getRows(index, r, 0, r, ends[1])[0], info = cells.row(index, r), line = [];
            for (let c = 0; c <= ends[1]; c++) {
                const id = cells.style(index, r, c), v = values[c], formula = cells.formula(index, r, c), m = merged.get(r + ' ' + c), link = sheet._links.get(P.refName(r, c)), raw = cells.raw(index, r, c), a = { 'table:style-name': look(id) || ((sheet._cols.get(c) || {}).style ? 'Default' : undefined), 'table:content-validation-name': checks.length ? checked(r, c) : undefined };
                if (formula) a['table:formula'] = 'of:=' + toOdf(book, formula, r);
                if (m) Object.assign(a, { 'table:number-columns-spanned': m.c1 - m.c0 + 1, 'table:number-rows-spanned': m.r1 - m.r0 + 1 });
                let text = '';
                if (v !== null) {
                    const kind = book._styles.get(id).format, date = kind ? office.dateKind(kind) : 0;
                    if (v instanceof Date) Object.assign(a, { 'office:value-type': 'date', 'office:date-value': v.toISOString().slice(0, v.getTime() % 86400000 ? 19 : 10) });
                    else if (typeof v === 'number') Object.assign(a, date ? { 'office:value-type': 'time', 'office:time-value': time(raw) } : { 'office:value-type': kind && kind.includes('%') ? 'percentage' : 'float', 'office:value': String(v) });
                    else if (typeof v === 'boolean') Object.assign(a, { 'office:value-type': 'boolean', 'office:boolean-value': String(v) });
                    else a['office:value-type'] = 'string';
                    const shown = typeof v === 'string' ? v : typeof v === 'object' && v.error ? v.error : kind ? cells.text(index, r, c, kind) : String(v).toUpperCase();
                    if (typeof v === 'object' && v.error) Object.assign(a, { 'office:string-value': '', 'table:formula': a['table:formula'] || 'of:=' + v.error });
                    text = shown.split('\n').map((t) => el('text:p', {}, link ? el('text:a', { 'xlink:type': 'simple', 'xlink:href': link.startsWith('#') ? '#' + link.slice(1).replace(/!([^!]*)$/, '.$1') : link }, spaces(t) || ' ') : spaces(t))).join('');
                }
                line.push(el(covered.has(r + ' ' + c) ? 'table:covered-table-cell' : 'table:table-cell', a, text));
            }
            while (line.length > 1 && line[line.length - 1] === '<table:table-cell/>') line.pop();
            const height = info.height ? w.auto('table-row', el('style:table-row-properties', { 'style:row-height': pt(info.height), 'style:use-optimal-row-height': 'false' })) : undefined;
            lines.push(el('table:table-row', { 'table:style-name': height, 'table:visibility': info.hidden ? 'collapse' : undefined }, repeat(line, 'table:number-columns-repeated')));
        }
        // Below them, the rows that have nothing but a validation, as many at once as are alike.
        const turns = [...new Set([ends[0] + 1, ...checks.flatMap((v) => [v.r0, v.r1 + 1])])].filter((r) => r > ends[0]).sort((a, b) => a - b);
        const below = turns.slice(0, -1).map((r, i) => {
            const n = turns[i + 1] - r, line = Array.from({ length: ends[1] + 1 }, (_, c) => el('table:table-cell', { 'table:content-validation-name': checked(r, c) }));
            return el('table:table-row', { 'table:number-rows-repeated': n > 1 ? n : undefined }, repeat(line, 'table:number-columns-repeated'));
        });
        const corner = (o) => {
            const at = P.needRef(o.at);
            let x = (o.dx || 0) * 0.75, y = (o.dy || 0) * 0.75;
            for (let c = 0; c < at.c0; c++) x += ((sheet._cols.get(c) || {}).width || 9.14) * CHAR;
            for (let r = 0; r < Math.min(at.r0, 100000); r++) y += cells.row(index, r).height || 15;
            return { 'svg:x': pt(x), 'svg:y': pt(y) };
        };
        const pictures = sheet.images.map((i) => {
            const m = w.picture(i.data, 'image'), own = sheet._images.find((x) => x.at === i.at) || {};
            return w.frame({ ...corner(i), 'svg:width': pt((i.width || m.width) * 0.75), 'svg:height': pt((i.height || m.height) * 0.75) }, m, own.alt);
        });
        for (const c of chartsOf(sheet)) {
            const wide = c.width * 0.75, high = c.height * 0.75, refs = c.series.flatMap((s) => [s.nameRef, s.values, s.categories]).map((x) => x && chartAddress(book, x.ref)).filter((x) => x);
            pictures.push(Odf.chartFrame(w, { ...corner(c), 'svg:width': pt(wide), 'svg:height': pt(high) }, Odf.chartXml(c, wide, high, (ref) => chartAddress(book, ref)), undefined, [...new Set(refs)]));
        }
        if (sheet.state !== 'visible') attrs['table:style-name'] = w.auto('table', '<style:table-properties table:display="false"/>', { 'style:master-page-name': 'Default' });
        return el('table:table', attrs, [pictures.length && el('table:shapes', {}, pictures), repeat(columns, 'table:number-columns-repeated'), repeat(lines, 'table:number-rows-repeated'), ...below, office.odsRules.writeFormats(sheet, ruleStyles, TOOLS)]);
    };
    const write = (book) => {
        if (!book.sheets.length) book.add();
        book._calculated();
        const w = new Odf.Writer(), looks = new Map(), ruleStyles = [], checks = office.odsRules.writeValidations(book, TOOLS), tables = book.sheets.map((s) => writeSheet(w, s, looks, checks.on.get(s), ruleStyles)), names = Object.entries(book.names), base = book._styles.base;
        const address = (s, a) => '$' + quoted(s.name) + '.' + P.absolute(a).split(':').map((x, i) => i ? '$' + quoted(s.name) + '.' + x : x).join(':');
        const named = names.map(([name, text]) => {
            const m = /^(?:'((?:[^']|'')+)'|([^'!]+))!(\$?[A-Z]+\$?\d+(?::\$?[A-Z]+\$?\d+)?)$/i.exec(text), on = m && (m[1] ? m[1].replace(/''/g, "'") : m[2]), origin = '$' + quoted(book.sheets[0].name) + '.$A$1';
            return on && book.has(on) ? el('table:named-range', { 'table:name': name, 'table:base-cell-address': origin, 'table:cell-range-address': address(book.sheet(on), P.needRef(m[3])) }) : el('table:named-expression', { 'table:name': name, 'table:base-cell-address': origin, 'table:expression': 'of:=' + toOdf(book, text, 0) });
        });
        const ranges = book.sheets.flatMap((s, i) => {
            const ref = s._filter && (s._filter.xml ? (/ref="([^"]+)"/.exec(s._filter.xml) || [])[1] : s._filter);
            return [...(ref ? [['__Anonymous_Sheet_DB__' + i, P.needRef(ref), true]] : []), ...s._tables.map((t) => [t.name, t.area, t.filter])].map(([name, a, buttons]) => el('table:database-range', { 'table:name': name, 'table:target-range-address': address(s, a).replace(/\$/g, ''), 'table:display-filter-buttons': buttons ? 'true' : undefined }));
        });
        const item = (name, type, value) => '<config:config-item config:name="' + name + '" config:type="' + type + '">' + value + '</config:config-item>';
        const views = book.sheets.map((s) => '<config:config-item-map-entry config:name="' + esc(s.name) + '">' + (s._frozen ? [['Horizontal', s._frozen.c], ['Vertical', s._frozen.r]].map(([side, n]) => n ? item(side + 'SplitMode', 'short', 2) + item(side + 'SplitPosition', 'int', n) : '').join('')
            + item('ActiveSplitRange', 'short', s._frozen.r && s._frozen.c ? 3 : s._frozen.r ? 2 : 1) + item('PositionLeft', 'int', 0) + item('PositionRight', 'int', s._frozen.c) + item('PositionTop', 'int', 0) + item('PositionBottom', 'int', s._frozen.r) : '')
            + item('ZoomType', 'short', 0) + item('ZoomValue', 'int', s.zoom) + item('ShowGrid', 'boolean', s.gridLines) + '</config:config-item-map-entry>').join('');
        const settings = '<config:config-item-set config:name="ooo:view-settings"><config:config-item-map-indexed config:name="Views"><config:config-item-map-entry>' + item('ViewId', 'string', 'view1') + '<config:config-item-map-named config:name="Tables">' + views + '</config:config-item-map-named>'
            + item('ActiveTable', 'string', esc((book.active || book.sheets[0]).name)) + '</config:config-item-map-entry></config:config-item-map-indexed></config:config-item-set>';
        const body = el('office:spreadsheet', {}, [book.date1904 && '<table:calculation-settings><table:null-date table:date-value="1904-01-01"/></table:calculation-settings>', checks.xml, ...tables, named.length && el('table:named-expressions', {}, named), ranges.length && el('table:database-ranges', {}, ranges)]);
        return w.finish('spreadsheet', body, book.properties, {
            styles: el('style:default-style', { 'style:family': 'table-cell' }, el('style:text-properties', textAttrs({ font: base.font, size: base.size }))) + '<style:style style:name="Default" style:family="table-cell"/>' + ruleStyles.join(''),
            masterStyles: '<style:page-layout style:name="pm1"/>', master: '<style:master-page style:name="Default" style:page-layout-name="pm1"/>', settings,
        });
    };

    // ---- reading -------------------------------------------------------------------------------

    const readStyle = (reader, name) => {
        const chain = reader.chain('table-cell', name), cell = reader.properties(chain, 'table-cell'), para = reader.properties(chain, 'paragraph'), s = clean(readText(reader.properties(chain, 'text')));
        for (const k of ['background', 'caps', 'smallCaps']) delete s[k];
        const fill = fromRgb(cell['fo:background-color']), align = para['fo:text-align'], border = {};
        if (fill) s.fill = fill;
        if (align && cell['style:text-align-source'] !== 'value-type') s.align = { start: 'left', end: 'right' }[align] || align;
        if (!/^(left|right|center|justify)$/.test(s.align || 'left')) delete s.align;
        if (/^(top|middle|bottom)$/.test(cell['style:vertical-align'] || '')) s.valign = cell['style:vertical-align'];
        if (cell['fo:wrap-option'] === 'wrap') s.wrap = true;
        if (cell['style:shrink-to-fit'] === 'true') s.shrink = true;
        const angle = parseFloat(cell['style:rotation-angle'] || '0');
        if (angle) s.rotate = angle > 180 ? 450 - angle : Math.min(90, angle);
        if (cell['style:cell-protect'] === 'none') s.locked = false;
        for (const side of ['left', 'right', 'top', 'bottom']) {
            const m = /^([\d.]+\w*)\s+(\w+)\s+(#\w+)/.exec(cell['fo:border-' + side] || cell['fo:border'] || '');
            if (!m || m[2] === 'none') continue;
            const w = pts(m[1]) || 0.75;
            border[side] = { style: m[2] === 'double' ? 'double' : m[2] === 'dashed' ? 'dashed' : m[2] === 'dotted' ? 'dotted' : w > 2 ? 'thick' : w > 1.2 ? 'medium' : 'thin', color: fromRgb(m[3]) };
        }
        if (Object.keys(border).length) s.border = border;
        const data = chain.map((x) => x.node.attrs['style:data-style-name']).filter((x) => x).pop(), format = data ? excelFormat(reader, data) : '';
        if (format && format !== 'General') s.format = format;
        return s;
    };
    // Gives a sheet a chart that was read: by the block its ranges make, if they make one.
    const addChart = (sheet, { series, ...o }, at) => {
        const lead = series[0] && series[0].categories, on = lead && lead.ref ? lead.sheet : null, a = on ? lead.area : null, text = (s) => s.nameRef ? String(sheet._chartRange(s.nameRef.ref).sheet._cells.get(sheet._chartRange(s.nameRef.ref).sheet._index, s.nameRef.area.r0, s.nameRef.area.c0) || '') : s.name;
        const block = !!a && a.c0 === a.c1 && a.r0 > 0 && series.every((s, i) => {
            const v = s.values.area, n = s.nameRef && s.nameRef.area;
            return s.values.ref && n && s.categories.ref === lead.ref && s.values.sheet === on && s.nameRef.sheet === on && v.r0 === a.r0 && v.r1 === a.r1 && v.c0 === a.c0 + 1 + i && v.c1 === v.c0 && n.r0 === a.r0 - 1 && n.c0 === v.c0;
        });
        const page = sheet._book.has(on) ? sheet._book.sheet(on) : null, heads = block && page ? series.map((s) => page._cells.get(page._index, a.r0 - 1, s.values.area.c0)) : [];
        if (heads.some((v) => typeof v === 'string')) {
            Object.assign(o, { data: P.quoteSheet(on) + '!' + P.absolute({ r0: a.r0 - 1, c0: a.c0, r1: a.r1, c1: a.c0 + series.length }) });
            if (series.every((s) => s.color)) o.colors = series.map((s) => s.color);
        } else {
            const of = (x) => x ? x.ref || x.cells : undefined;
            o.series = series.map((s) => ({ name: text(s) || undefined, values: of(s.values), categories: of(s.categories), color: s.color }));
        }
        try {
            sheet.chart({ ...o, at });
        } catch {
            return;  // of ranges that are not there
        }
    };
    const readSheet = (book, reader, node) => {
        const sheet = book.add(node.attrs['table:name']), index = sheet._index, ids = new Map(), cells = book._cells, late = [], charts = [], checks = new office.odsRules.Named();
        const styleId = (name) => {
            if (!name) return 0;
            if (!ids.has(name)) ids.set(name, book._styles.add(P.checkStyle(readStyle(reader, name))));
            return ids.get(name);
        };
        if (reader.properties(reader.chain('table', node.attrs['table:style-name']), 'table')['table:display'] === 'false') sheet.state = 'hidden';
        const defaults = [];
        let col = 0;
        const columns = (n, hidden) => {
            for (const c of kids(n)) {
                if (/^table:table-(header-columns|columns|column-group)$/.test(c.name)) columns(c);
                if (c.name !== 'table:table-column') continue;
                const n = Math.min(P.MAX_COL - col, Number(c.attrs['table:number-columns-repeated'] || 1)), wide = pts(reader.properties(reader.chain('table-column', c.attrs['table:style-name']), 'table-column')['style:column-width']), id = styleId(c.attrs['table:default-cell-style-name']), o = {};
                if (wide !== undefined) o.width = Math.round(wide / CHAR * 100) / 100;
                if (/^(collapse|filter)$/.test(c.attrs['table:visibility'] || '')) o.hidden = true;
                if (id) o.style = id;
                for (let i = 0; i < n; i++, col++) {
                    defaults[col] = id;
                    if (id) cells.setColumnStyle(index, col, id);
                    if (col + n - i < P.MAX_COL && (o.hidden || id || Math.abs((o.width || 9.14) - 12.19) > 0.05)) sheet._cols.set(col, { ...o });
                }
            }
        };
        columns(node);
        const epoch = reader.epoch;
        const value = (a, c) => {
            const v = a['office:value'];
            switch (a['office:value-type'] || a['calcext:value-type']) {
                case 'float': case 'percentage': case 'currency': return Number(v);
                case 'boolean': return a['office:boolean-value'] === 'true';
                case 'date': {
                    const d = new Date(/T/.test(a['office:date-value']) ? a['office:date-value'].slice(0, 19) + 'Z' : a['office:date-value'] + 'T00:00:00Z');
                    return Number.isNaN(d.getTime()) || d.getTime() < epoch ? { text: a['office:date-value'] } : d;
                }
                case 'time': {
                    const m = /^(-)?P(?:(\d+)D)?T(?:(\d+)H)?(?:(\d+)M)?(?:([\d.,]+)S)?/.exec(a['office:time-value'] || '');
                    return m ? (m[1] ? -1 : 1) * (Number(m[2] || 0) + Number(m[3] || 0) / 24 + Number(m[4] || 0) / 1440 + Number((m[5] || '0').replace(',', '.')) / 86400) : null;
                }
                default: {
                    const lines = kids(c, 'text:p');
                    if (!lines.length) return a['office:string-value'] ? { text: a['office:string-value'] } : null;
                    const text = lines.map((p) => {
                        const runs = [];
                        reader.inline(p, {}, runs);
                        return reader.finished(runs).map((r) => r.text || '').join('');
                    }).join('\n');
                    return /^#(N\/A|DIV\/0!|VALUE!|REF!|NAME\?|NUM!|NULL!)$/.test(text) && a['table:formula'] ? { error: text } : { text };
                }
            }
        };
        let r = 0;
        const rows = (n) => {
            for (const line of kids(n)) {
                if (/^table:table-(header-rows|rows|row-group)$/.test(line.name)) rows(line);
                if (line.name !== 'table:table-row' || r >= P.MAX_ROW) continue;
                const count = Math.min(P.MAX_ROW - r, Number(line.attrs['table:number-rows-repeated'] || 1)), values = [], styles = [];
                let c = 0, any = false;
                for (const x of kids(line)) {
                    if (x.name !== 'table:table-cell' && x.name !== 'table:covered-table-cell') continue;
                    const a = x.attrs, n = Math.min(P.MAX_COL - c, Number(a['table:number-columns-repeated'] || 1)), v = value(a, x), f = a['table:formula'], full = v !== null || f;
                    if (a['table:content-validation-name']) checks.add(a['table:content-validation-name'], r, c, count, n);
                    // What only fills the rest of the sheet has no cells.
                    if (!full && n > 1000) {
                        c += n;
                        continue;
                    }
                    for (let i = 0; i < n; i++, c++) {
                        if (full) values[c] = v;
                        styles[c] = a['table:style-name'] ? styleId(a['table:style-name']) : defaults[c] || 0;
                        if (f) late.push([r, c, fromOdf(f), a['table:number-matrix-columns-spanned'] ? { rows: Number(a['table:number-matrix-rows-spanned'] || 1), columns: Number(a['table:number-matrix-columns-spanned']) } : null, count]);
                        any = any || !!full || (styles[c] || 0) !== (defaults[c] || 0);
                    }
                    const wide = Number(a['table:number-columns-spanned'] || 1), high = Number(a['table:number-rows-spanned'] || 1), link = kids(x, 'text:p').map((p) => kid(p, 'text:a')).find((l) => l);
                    if (wide > 1 || high > 1) sheet._merges.push({ r0: r, c0: c - n, r1: r + high - 1, c1: c - n + wide - 1 });
                    if (link && link.attrs['xlink:href']) sheet._links.set(P.refName(r, c - n), link.attrs['xlink:href'].replace(/^#(.*)\.([A-Z]+\d+)$/, '#$1!$2'));
                    for (const f of kids(x, 'draw:frame')) picture(f, P.refName(r, c - n));
                }
                const height = reader.properties(reader.chain('table-row', line.attrs['table:style-name']), 'table-row'), info = {};
                if (height['style:use-optimal-row-height'] === 'false' && pts(height['style:row-height'])) info.height = Math.round(pts(height['style:row-height']) * 100) / 100;
                if (/^(collapse|filter)$/.test(line.attrs['table:visibility'] || '')) info.hidden = true;
                if (any || (count < 10000 && (info.height || info.hidden))) {
                    for (let k = 0; k < (any ? Math.min(count, 65536) : count); k++) {
                        if (any) cells.setRows(index, r + k, 0, [Array.from(values, (v) => v === undefined ? null : v)], false);
                        for (let i = 0; i < styles.length && any;) {
                            let to = i;
                            while (to + 1 < styles.length && styles[to + 1] === styles[i]) to++;
                            if (styles[i]) cells.setStyle(index, r + k, i, r + k, to, styles[i]);
                            i = to + 1;
                        }
                        if (info.height || info.hidden) cells.setRow(index, r + k, info);
                    }
                }
                r += count;
            }
        };
        const picture = (f, at) => {
            const object = Odf.objectOf(reader.archive, f), chart = object && Odf.readChart(object), w = pts(f.attrs['svg:width']), h = pts(f.attrs['svg:height']);
            if (chart && P.CHARTS.includes(chart.type)) {
                charts.push([{ ...chart, ...(w && h ? { width: w / 0.75, height: h / 0.75 } : {}) }, at]);
                return;
            }
            const bytes = reader.image(f);
            if (bytes && office.imageInfo(bytes)) sheet.image(at, bytes, w && h ? { width: w / 0.75, height: h / 0.75, alt: textOf(kid(f, 'svg:desc')) || undefined } : {});
        };
        rows(node);
        for (const f of kids(kid(node, 'table:shapes'), 'draw:frame')) {
            let [x, y] = [pts(f.attrs['svg:x']) || 0, pts(f.attrs['svg:y']) || 0], c = 0, r = 0;
            const wide = (i) => ((sheet._cols.get(i) || {}).width || 9.14) * CHAR;
            while (c < 1000 && x >= wide(c) - 0.5) x -= wide(c++);
            while (r < 10000 && y >= (cells.row(index, r).height || 15) - 0.5) y -= cells.row(index, r++).height || 15;
            picture(f, P.refName(r, c));
        }
        return () => {  // when every sheet and name is there
            for (const [r, c, formula, matrix, count] of late) for (let k = 0; k < Math.min(count, 65536); k++) {
                try {
                    cells.set(index, r + k, c, matrix ? { formula, range: P.areaName({ r0: r + k, c0: c, r1: r + k + matrix.rows - 1, c1: c + matrix.columns - 1 }) } : { formula }, true);
                } catch {
                    continue;  // one Excel has no words for: the value stays
                }
            }
            for (const [chart, at] of charts) addChart(sheet, chart, at);
            office.odsRules.readFormats(reader, sheet, node, TOOLS);
            checks.apply(sheet, reader.body('spreadsheet'), TOOLS);
        };
    };
    const read = (probe) => {
        const reader = new Odf.Reader(probe.archive), body = reader.body('spreadsheet'), nullDate = kid(kid(body, 'table:calculation-settings'), 'table:null-date');
        if (!body) throw new Error('bro.sheet.open: the file has no sheets');
        const book = new Workbook({ date1904: !!nullDate && nullDate.attrs['table:date-value'] === '1904-01-01' }), base = reader.defaults.get('table-cell'), given = base && readText((kid(base, 'style:text-properties') || { attrs: {} }).attrs);
        reader.epoch = book.date1904 ? Date.UTC(1904, 0, 1) : Date.UTC(1900, 0, 1);
        if (given) book._styles.base = { font: given.font || 'Calibri', size: given.size || 11 };
        book._sync();
        const finish = kids(body, 'table:table').map((t) => readSheet(book, reader, t));
        if (!book.sheets.length) book.add();
        const area = (text) => {
            const f = fromOdf('=[' + String(text).split(':').map((p) => p.includes('.') ? p : '.' + p).join(':') + ']').replace(/!([^!:]*):[^:]*!/, '!$1:');
            const at = f.lastIndexOf('!'), name = at > 0 ? f.slice(0, at).replace(/^'|'$/g, '').replace(/''/g, "'") : '';
            return book.has(name) ? { sheet: book.sheet(name), ref: f.slice(at + 1), text: f } : null;
        };
        for (const n of kids(kid(body, 'table:named-expressions'))) {
            const a = n.attrs, at = n.name === 'table:named-range' ? area(a['table:cell-range-address']) : null, text = at ? P.quoteSheet(at.sheet.name) + '!' + P.absolute(P.needRef(at.ref)) : a['table:expression'] ? fromOdf(a['table:expression']) : null;
            try {
                if (text) book.define(a['table:name'], text);
            } catch {
                continue;  // not a name Excel allows
            }
        }
        for (const n of kids(kid(body, 'table:database-ranges'), 'table:database-range')) {
            const at = n.attrs['table:display-filter-buttons'] === 'true' ? area(n.attrs['table:target-range-address']) : null;
            if (at && P.parseRef(at.ref)) at.sheet.filter(at.ref);
        }
        book._sync();
        for (const f of finish) f();
        const settings = probe.archive.has('settings.xml') ? office.parseXml(probe.archive.read('settings.xml')) : null;
        const walk = (n, table) => {
            const name = n.attrs['config:name'], sheet = table && book.has(table) ? book.sheet(table) : null;
            if (n.name === 'config:config-item' && name === 'ActiveTable' && book.has(textOf(n))) book.active = book.sheet(textOf(n));
            if (n.name === 'config:config-item-map-entry' && sheet) {
                const items = new Map(kids(n).map((i) => [i.attrs['config:name'], textOf(i)])), r = items.get('VerticalSplitMode') === '2' ? Number(items.get('VerticalSplitPosition')) : 0, c = items.get('HorizontalSplitMode') === '2' ? Number(items.get('HorizontalSplitPosition')) : 0;
                if (r || c) sheet._frozen = { r, c };
                if (items.get('ShowGrid') === 'false') sheet.gridLines = false;
                if (Number(items.get('ZoomValue')) > 0) sheet.zoom = Number(items.get('ZoomValue'));
            }
            for (const c of kids(n)) walk(c, name === 'Tables' ? c.attrs['config:name'] : null);
        };
        if (settings) walk(settings, null);
        book.properties = reader.meta();
        book._stale = true;
        return book;
    };

    office.addFormat('sheet', { ext: ['ods', 'ots'], is: (p) => /opendocument\.spreadsheet/.test(p.mime), read, write });
})();
