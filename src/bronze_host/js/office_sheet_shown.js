// How the conditional formats of a bro.sheet sheet come out for its cells, for
// whoever draws them (docs/sheet-edit-api.js). Formulas, sorted numbers and repeated
// values are worked out in src/office/sheet_ask.cpp, a block of cells at a time;
// blocks are kept until a value or a rule changes.

(function () {
    const office = globalThis.__bro_office;
    const P = office.sheetParts;
    const { NS, kids, kid, textOf } = office;
    const { Sheet, Workbook } = globalThis.bro.sheet;
    const ROWS = 64, COLS = 32;  // of a block

    const parse = (xml) => office.parseXml(xml.replace(/^<[^\s\/>]+/, (m) => m + ' xmlns="' + NS.s + '" xmlns:r="' + NS.r + '"'));
    const clock = () => {
        const now = new Date();
        return now.getTime() - now.getTimezoneOffset() * 60000;
    };
    const SIGNS = { greaterThan: '>', greaterThanOrEqual: '>=', lessThan: '<', lessThanOrEqual: '<=', equal: '=', notEqual: '<>' };
    const rgb = (hex) => [1, 3, 5].map((i) => parseInt(hex.slice(i, i + 2), 16));
    const between = (a, b, t) => '#' + rgb(a).map((v, i) => Math.round(v + (rgb(b)[i] - v) * t).toString(16).padStart(2, '0')).join('').toUpperCase();

    // What a rule compares with, read from the cells once: its numbers in order, and
    // the places its colours, bars or icons begin.
    class Rule {
        constructor(sheet, areas, node, told) {
            this.sheet = sheet;
            this.areas = areas;
            this.node = node;
            this.told = told;
            this.style = told.style && Object.keys(told.style).length ? told.style : null;
            this.stop = !!told.stop;
        }
        get flat() { return this.areas.flatMap((a) => [a.r0, a.c0, a.r1, a.c1]); }
        get numbers() {
            if (!this.sorted) this.sorted = new Float64Array(this.sheet._cells.numbers(this.sheet._index, this.flat).slice().buffer);
            return this.sorted;
        }
        get repeats() {
            if (!this.twice) this.twice = new Set(this.sheet._cells.repeated(this.sheet._index, this.flat));
            return this.twice;
        }
        // Each cfvo as { v, over }: `over` when a value has to be above it.
        places(node) {
            if (this.at) return this.at;
            const s = this.numbers, low = s[0], high = s[s.length - 1], first = this.areas[0];
            return this.at = kids(node, 'cfvo').map((n) => {
                const { type, val, gte } = n.attrs, t = Number(val), over = gte === '0' || gte === 'false';
                const number = () => {
                    if (val !== undefined && val.trim() !== '' && Number.isFinite(t)) return t;
                    try {
                        const v = this.sheet._cells.evaluate(this.sheet._index, first.r0, first.c0, office.formulaFromFile(val || ''), clock());
                        return typeof v === 'number' ? v : NaN;
                    } catch {
                        return NaN;
                    }
                };
                if (type === 'min' || type === 'autoMin') return { v: low, least: true };
                if (type === 'max' || type === 'autoMax') return { v: high, most: true };
                const n01 = type === 'percent' || type === 'percentile' ? number() / 100 : 0;
                if (type === 'percent') return { v: low + (high - low) * n01, over };
                if (type === 'percentile') {
                    const k = Math.max(0, Math.min(1, n01)) * (s.length - 1), i = Math.floor(k);
                    return { v: s[i] + ((i + 1 < s.length ? s[i + 1] : s[i]) - s[i]) * (k - i), over };
                }
                return { v: number(), over };
            });
        }
        // The rule as a formula for its first cell, or null when it is none.
        get formula() {
            const n = this.node, f = kids(n, 'formula').map((x) => office.formulaFromFile(textOf(x))), a = this.areas[0], c = P.refName(a.r0, a.c0);
            if (n.attrs.type !== 'cellIs') return f.length ? f[0] : null;
            const how = n.attrs.operator, sign = SIGNS[how];
            if (sign) return f.length ? c + sign + '(' + f[0] + ')' : null;
            if (f.length < 2) return null;
            return how === 'notBetween' ? 'OR(' + c + '<(' + f[0] + '),' + c + '>(' + f[1] + '))' : 'AND(' + c + '>=(' + f[0] + '),' + c + '<=(' + f[1] + '))';
        }
        // For the cells of `a`, by row, whether the rule holds; `number(r, c)` a cell's number or null.
        holds(a, number) {
            const { type, ...o } = this.node.attrs, cells = this.sheet._cells, index = this.sheet._index;
            const by = (test) => {
                const out = [];
                for (let r = a.r0; r <= a.r1; r++) for (let c = a.c0; c <= a.c1; c++) {
                    const v = number(r, c);
                    out.push(v !== null && test(v));
                }
                return out;
            };
            if (type === 'duplicateValues' || type === 'uniqueValues') {
                const want = type === 'duplicateValues';
                return Array.from(cells.keys(index, a.r0, a.c0, a.r1, a.c1), (k) => k !== '' && this.repeats.has(k) === want);
            }
            const s = this.numbers;
            if (type === 'top10') {
                if (!s.length) return by(() => false);
                const rank = Number(o.rank || 10), k = Math.min(s.length, Math.max(1, o.percent === '1' ? Math.floor(s.length * rank / 100) : rank));
                const edge = o.bottom === '1' ? s[k - 1] : s[s.length - k];
                return by((v) => o.bottom === '1' ? v <= edge : v >= edge);
            }
            if (type === 'aboveAverage') {
                if (!s.length) return by(() => false);
                const above = o.aboveAverage !== '0', mean = s.reduce((x, y) => x + y, 0) / s.length;
                const spread = Number(o.stdDev || 0) * (s.length > 1 ? Math.sqrt(s.reduce((x, y) => x + (y - mean) * (y - mean), 0) / (s.length - 1)) : 0), edge = above ? mean + spread : mean - spread;
                return by((v) => (o.equalAverage === '1' && v === edge) || (above ? v > edge : v < edge));
            }
            const f = this.formula, first = this.areas[0];
            return f === null ? by(() => false) : cells.holds(index, a.r0, a.c0, a.r1, a.c1, f, first.r0, first.c0, clock());
        }
        // What a colour scale, data bar or icon set makes of a number; null for nothing.
        shows(v) {
            const n = this.node, scale = kid(n, 'colorScale'), bar = kid(n, 'dataBar'), icons = kid(n, 'iconSet'), at = this.places(scale || bar || icons);
            if (at.some((p) => !Number.isFinite(p.v))) return null;
            if (scale) {
                const colors = this.told.scale;
                if (at.length < 2 || colors.length < at.length) return null;
                let i = 0;
                while (i < at.length - 2 && v > at[i + 1].v) i++;
                const wide = at[i + 1].v - at[i].v, t = wide > 0 ? Math.max(0, Math.min(1, (v - at[i].v) / wide)) : v > at[i].v ? 1 : 0;
                return { style: { fill: between(colors[i], colors[i + 1], t) } };
            }
            if (bar) {
                if (at.length < 2) return null;
                const lo = at[0].least ? Math.min(0, at[0].v) : at[0].v, hi = at[1].most ? Math.max(0, at[1].v) : at[1].v;
                if (!(hi > lo)) return null;
                const axis = Math.max(0, Math.min(1, -lo / (hi - lo))), x = Math.max(0, Math.min(1, (v - lo) / (hi - lo)));
                return { bar: { at: Math.min(axis, x), size: Math.abs(x - axis), axis, color: v < 0 && lo < 0 ? '#FF0000' : this.told.bars } };
            }
            let index = 0;
            for (let i = 1; i < at.length; i++) if (at[i].over ? v > at[i].v : v >= at[i].v) index = i;
            return { icon: { set: this.told.icons, index: this.told.reverse ? at.length - 1 - index : index, count: at.length } };
        }
    }

    const rulesOf = (sheet) => {
        const all = [];
        for (const xml of sheet._rules) {
            const n = parse(xml), areas = (n.attrs.sqref || '').split(/\s+/).map((r) => P.parseRef(r)).filter((a) => a);
            for (const r of kids(n, 'cfRule')) all.push([Number(r.attrs.priority || 0), areas, r]);
        }
        const told = sheet.highlights;  // the same rules in the same order
        return all.sort((a, b) => a[0] - b[0]).map(([, areas, node], i) => new Rule(sheet, areas, node, told[i])).filter((r) => r.areas.length);
    };
    const ready = (sheet) => {
        const book = sheet._book;
        book._calculated();
        const had = sheet._shown, runs = book._runs || 0;
        if (had && had.runs === runs && had.rules.length === sheet._rules.length && had.rules.every((x, i) => x === sheet._rules[i])) return had;
        return sheet._shown = { runs, rules: sheet._rules.slice(), list: rulesOf(sheet), blocks: new Map() };
    };

    const blockOf = (sheet, shown, row, col) => {
        const key = row * (P.MAX_COL / COLS) + col, had = shown.blocks.get(key);
        if (had) return had;
        const block = { r0: row * ROWS, c0: col * COLS, r1: row * ROWS + ROWS - 1, c1: col * COLS + COLS - 1 };
        const out = new Array(ROWS * COLS).fill(null), stopped = new Set(), numbers = new Map(), index = sheet._index;
        const number = (r, c) => {
            const k = r * P.MAX_COL + c;
            if (!numbers.has(k)) numbers.set(k, sheet._cells.raw(index, r, c));
            return numbers.get(k);
        };
        for (const rule of shown.list) {
            const drawn = ['colorScale', 'dataBar', 'iconSet'].includes(rule.node.attrs.type), done = new Set();
            for (const b of rule.areas) {
                const a = { r0: Math.max(b.r0, block.r0), c0: Math.max(b.c0, block.c0), r1: Math.min(b.r1, block.r1), c1: Math.min(b.c1, block.c1) };
                if (a.r0 > a.r1 || a.c0 > a.c1) continue;
                const holds = drawn ? null : rule.holds(a, number);
                for (let r = a.r0, i = 0; r <= a.r1; r++) for (let c = a.c0; c <= a.c1; c++, i++) {
                    const k = (r - block.r0) * COLS + c - block.c0;
                    if (stopped.has(k) || done.has(k)) continue;
                    done.add(k);
                    if (drawn) {
                        const v = number(r, c), looks = v === null ? null : rule.shows(v);
                        if (!looks) continue;
                        const o = out[k] = out[k] || {};
                        if (looks.style) o.style = { ...looks.style, ...o.style };
                        if (looks.bar && !o.bar) o.bar = looks.bar;
                        if (looks.icon && !o.icon) o.icon = looks.icon;
                        if (rule.told.only) o.only = true;
                        continue;
                    }
                    if (!holds[i]) continue;
                    // Of two rules that hold the first has the say.
                    if (rule.style) {
                        const o = out[k] = out[k] || {};
                        o.style = { ...rule.style, ...o.style };
                    }
                    if (rule.stop) stopped.add(k);
                }
            }
        }
        if (shown.blocks.size > 512) shown.blocks.clear();
        shown.blocks.set(key, out);
        return out;
    };

    const { calculate } = Workbook.prototype;
    const define = (to, members) => Object.defineProperties(to.prototype, Object.getOwnPropertyDescriptors(members));
    define(Workbook, {
        calculate(options) {
            const stale = this._stale, report = calculate.call(this, options);
            if (stale || report.worked) this._runs = (this._runs || 0) + 1;
            return report;
        },
    });
    define(Sheet, {
        // What the conditional formats make of a cell: { style, bar, icon, only }, or null
        // when none holds; for a range, rows of those.
        highlighted(ref, col) {
            const one = typeof ref === 'number', a = one ? { r0: ref - 1, c0: col - 1, r1: ref - 1, c1: col - 1 } : P.needRef(ref), shown = ready(this);
            const at = (r, c) => !shown.list.length ? null : blockOf(this, shown, Math.floor(r / ROWS), Math.floor(c / COLS))[(r % ROWS) * COLS + c % COLS];
            if (a.r0 === a.r1 && a.c0 === a.c1) return at(a.r0, a.c0);
            const cut = this._area(P.areaName(a)), out = [];
            for (let r = cut.r0; r <= cut.r1; r++) {
                const row = [];
                for (let c = cut.c0; c <= cut.c1; c++) row.push(at(r, c));
                out.push(row);
            }
            return out;
        },
    });
})();
