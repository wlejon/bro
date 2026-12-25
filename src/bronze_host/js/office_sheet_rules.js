// Conditional formats and data validation of bro.sheet's sheets, given and read as
// objects (docs/sheet-data-api.js). A sheet keeps both as the XML they are in its part.

(function () {
    const office = globalThis.__bro_office;
    const P = office.sheetParts;
    const { NS, esc, el, kids, kid, textOf, needColor } = office;
    const Sheet = globalThis.bro.sheet.Sheet;

    const OPS = { '>': 'greaterThan', '>=': 'greaterThanOrEqual', '<': 'lessThan', '<=': 'lessThanOrEqual', '=': 'equal', '<>': 'notEqual', between: 'between', notBetween: 'notBetween' };
    const SIGNS = Object.fromEntries(Object.entries(OPS).map(([k, v]) => [v, k]));
    const quote = (s) => '"' + String(s).replace(/"/g, '""') + '"';
    const toFile = (f) => esc(office.formulaToFile(String(f).replace(/^=/, '')));
    const fromFile = (n) => n ? office.formulaFromFile(textOf(n)) : undefined;
    const serial = (d, sheet) => String(d.getTime() / 86400000 + (sheet._book.date1904 ? 24107 : 25569));
    // A value in a formula: a string is a text unless it starts with '='.
    const operand = (v, sheet) => v instanceof Date ? serial(v, sheet) : typeof v === 'string' && !v.startsWith('=') ? quote(v) : typeof v === 'boolean' ? String(v).toUpperCase() : String(v).replace(/^=/, '');
    const constant = (f) => {
        if (f === undefined) return undefined;
        if (/^"(?:[^"]|"")*"$/.test(f)) return f.slice(1, -1).replace(/""/g, '"');
        return f.trim() !== '' && Number.isFinite(Number(f)) ? Number(f) : /^(TRUE|FALSE)$/i.test(f) ? /^t/i.test(f) : '=' + f;
    };
    // A rule's or a validation's XML, which has no declarations of its own.
    const parse = (xml) => office.parseXml(xml.replace(/^<[^\s\/>]+/, (m) => m + ' xmlns="' + NS.s + '" xmlns:r="' + NS.r + '"'));
    const first = (area) => P.refName(area.r0, area.c0);

    // ---- conditional formats -----------------------------------------------------------

    const ICONS = ['3Arrows', '3ArrowsGray', '3Flags', '3TrafficLights1', '3TrafficLights2', '3Signs', '3Symbols', '3Symbols2', '4Arrows', '4ArrowsGray', '4RedToBlack', '4Rating', '4TrafficLights', '5Arrows', '5ArrowsGray', '5Rating', '5Quarters'];
    const TEXTS = {
        contains: ['containsText', 'containsText', (t, c) => 'NOT(ISERROR(SEARCH(' + t + ',' + c + ')))'], notContains: ['notContainsText', 'notContains', (t, c) => 'ISERROR(SEARCH(' + t + ',' + c + '))'],
        begins: ['beginsWith', 'beginsWith', (t, c) => 'LEFT(' + c + ',LEN(' + t + '))=' + t], ends: ['endsWith', 'endsWith', (t, c) => 'RIGHT(' + c + ',LEN(' + t + '))=' + t],
    };
    const TESTS = {
        blank: ['containsBlanks', (c) => 'LEN(TRIM(' + c + '))=0'], notBlank: ['notContainsBlanks', (c) => 'LEN(TRIM(' + c + '))>0'],
        error: ['containsErrors', (c) => 'ISERROR(' + c + ')'], notError: ['notContainsErrors', (c) => 'NOT(ISERROR(' + c + '))'],
    };
    const PERIODS = ['today', 'yesterday', 'tomorrow', 'last7Days', 'thisWeek', 'lastWeek', 'nextWeek', 'thisMonth', 'lastMonth', 'nextMonth'];

    // A threshold: a number, 'min', 'max', '50%' (percent), '50p' (percentile), or a formula with '='.
    const cfvo = (v, rest) => {
        const s = String(v), m = /^(-?[\d.]+)(%|p)$/.exec(s);
        if (s === 'min' || s === 'max') return el('cfvo', { type: s });
        if (m) return el('cfvo', { type: m[2] === '%' ? 'percent' : 'percentile', val: m[1], ...rest });
        return s.startsWith('=') ? el('cfvo', { type: 'formula', val: office.formulaToFile(s.slice(1)), ...rest }) : el('cfvo', { type: 'num', val: s, ...rest });
    };
    const readCfvo = (n) => {
        const { type, val } = n.attrs;
        return type === 'min' || type === 'max' ? type : type === 'percent' ? val + '%' : type === 'percentile' ? val + 'p' : type === 'formula' ? '=' + val : Number(val);
    };

    const ruleXml = (sheet, area, rule, priority) => {
        const c = first(area), styles = sheet._book._styles;
        const plain = (attrs, formulas) => el('cfRule', { ...attrs, priority, stopIfTrue: rule.stop || undefined }, (formulas || []).map((f) => el('formula', {}, toFile(f))));
        const looks = () => styles.dxf(rule.style || { fill: '#FFEB9C' });
        if (rule.scale) {
            if (rule.scale.length !== 2 && rule.scale.length !== 3) throw new TypeError('highlight: a scale has two or three colours');
            const at = rule.at || (rule.scale.length === 3 ? ['min', '50p', 'max'] : ['min', 'max']);
            if (at.length !== rule.scale.length) throw new TypeError('highlight: `at` has a place for each colour');
            return el('cfRule', { type: 'colorScale', priority }, el('colorScale', {}, [...at.map((v) => cfvo(v)), ...rule.scale.map((x) => el('color', { rgb: 'FF' + needColor(x, 'highlight') }))]));
        }
        if (rule.bars) {
            const at = rule.at || ['min', 'max'];
            return el('cfRule', { type: 'dataBar', priority }, el('dataBar', { showValue: rule.only ? '0' : undefined }, [cfvo(at[0]), cfvo(at[1]), el('color', { rgb: 'FF' + needColor(rule.bars, 'highlight') })]));
        }
        if (rule.icons) {
            const name = ICONS.find((x) => x.toLowerCase() === String(rule.icons).toLowerCase());
            if (!name) throw new TypeError('highlight: icons are ' + ICONS.join(', '));
            const n = Number(name[0]), at = rule.at || Array.from({ length: n }, (_, i) => Math.round(i * 100 / n) + '%');
            if (at.length !== n) throw new TypeError('highlight: ' + name + ' has ' + n + ' places in `at`');
            return el('cfRule', { type: 'iconSet', priority }, el('iconSet', { iconSet: name, reverse: rule.reverse || undefined, showValue: rule.only ? '0' : undefined }, at.map((v) => cfvo(v))));
        }
        if (rule.formula) return plain({ type: 'expression', dxfId: String(looks()) }, [rule.formula]);
        if (rule.top || rule.bottom) return plain({ type: 'top10', dxfId: String(looks()), bottom: rule.bottom ? 1 : undefined, percent: rule.percent || undefined, rank: rule.top || rule.bottom });
        if (rule.average) {
            if (rule.average !== 'above' && rule.average !== 'below') throw new TypeError("highlight: average is 'above' or 'below'");
            return plain({ type: 'aboveAverage', dxfId: String(looks()), aboveAverage: rule.average === 'below' ? '0' : undefined });
        }
        if (rule.date) {
            if (!PERIODS.includes(rule.date)) throw new TypeError('highlight: date is ' + PERIODS.join(', '));
            const f = {
                today: 'FLOOR(#,1)=TODAY()', yesterday: 'FLOOR(#,1)=TODAY()-1', tomorrow: 'FLOOR(#,1)=TODAY()+1', last7Days: 'AND(TODAY()-FLOOR(#,1)<=6,FLOOR(#,1)<=TODAY())',
                thisWeek: 'AND(TODAY()-ROUNDDOWN(#,0)<=WEEKDAY(TODAY())-1,ROUNDDOWN(#,0)-TODAY()<=7-WEEKDAY(TODAY()))', lastWeek: 'AND(TODAY()-ROUNDDOWN(#,0)>=(WEEKDAY(TODAY())),TODAY()-ROUNDDOWN(#,0)<(WEEKDAY(TODAY())+7))',
                nextWeek: 'AND(ROUNDDOWN(#,0)-TODAY()>(7-WEEKDAY(TODAY())),ROUNDDOWN(#,0)-TODAY()<(15-WEEKDAY(TODAY())))', thisMonth: 'AND(MONTH(#)=MONTH(TODAY()),YEAR(#)=YEAR(TODAY()))',
                lastMonth: 'AND(MONTH(#)=MONTH(EDATE(TODAY(),0-1)),YEAR(#)=YEAR(EDATE(TODAY(),0-1)))', nextMonth: 'AND(MONTH(#)=MONTH(EDATE(TODAY(),0+1)),YEAR(#)=YEAR(EDATE(TODAY(),0+1)))',
            }[rule.date];
            return plain({ type: 'timePeriod', dxfId: String(looks()), timePeriod: rule.date }, [f.replace(/#/g, c)]);
        }
        const when = rule.when;
        if (when in OPS) {
            const two = when === 'between' || when === 'notBetween', list = two ? rule.value : [rule.value];
            if (!Array.isArray(list) || (two && list.length !== 2) || list.some((v) => v === undefined)) throw new TypeError('highlight: ' + when + ' needs ' + (two ? 'value: [low, high]' : 'a value'));
            return plain({ type: 'cellIs', dxfId: String(looks()), operator: OPS[when] }, list.map((v) => operand(v, sheet)));
        }
        if (when in TEXTS) {
            const [type, operator, f] = TEXTS[when], text = String(rule.value);
            return plain({ type, dxfId: String(looks()), operator, text }, [f(quote(text), c)]);
        }
        if (when in TESTS) return plain({ type: TESTS[when][0], dxfId: String(looks()) }, [TESTS[when][1](c)]);
        if (when === 'duplicate' || when === 'unique') return plain({ type: when + 'Values', dxfId: String(looks()) });
        throw new TypeError('highlight: a rule has formula, scale, bars, icons, top, bottom, average, date, or when: ' + [...Object.keys(OPS), ...Object.keys(TEXTS), ...Object.keys(TESTS), 'duplicate', 'unique'].join(', '));
    };

    // What a differential format shows, as a style.
    const dxfStyle = (xml) => {
        const n = xml && parse(xml), out = {};
        if (!n) return out;
        const font = kid(n, 'font'), fill = kid(kid(n, 'fill'), 'patternFill'), format = kid(n, 'numFmt');
        const colour = (c) => !c ? undefined : c.attrs.rgb ? '#' + c.attrs.rgb.slice(-6).toUpperCase() : c.attrs.theme !== undefined ? { theme: Number(c.attrs.theme), tint: c.attrs.tint === undefined ? undefined : Number(c.attrs.tint) } : undefined;
        for (const [tag, key] of [['b', 'bold'], ['i', 'italic'], ['strike', 'strike'], ['u', 'underline']]) if (kid(font, tag) && office.flag(kid(font, tag), 'val')) out[key] = true;
        const color = colour(kid(font, 'color')), back = colour(kid(fill, 'bgColor')) || colour(kid(fill, 'fgColor'));
        if (color) out.color = color;
        if (back) out.fill = back;
        if (format) out.format = format.attrs.formatCode;
        return out;
    };
    const readRule = (ref, n, styles) => {
        const a = n.attrs, f = kids(n, 'formula').map(fromFile), out = { ref };
        const style = a.dxfId === undefined ? undefined : dxfStyle(styles.dxfs[Number(a.dxfId)]);
        const text = Object.keys(TEXTS).find((k) => TEXTS[k][0] === a.type), test = Object.keys(TESTS).find((k) => TESTS[k][0] === a.type);
        if (a.type === 'colorScale') {
            const s = kid(n, 'colorScale');
            out.scale = kids(s, 'color').map((c) => c.attrs.rgb ? '#' + c.attrs.rgb.slice(-6).toUpperCase() : '#000000');
            out.at = kids(s, 'cfvo').map(readCfvo);
        } else if (a.type === 'dataBar') {
            const s = kid(n, 'dataBar'), c = kid(s, 'color');
            out.bars = c && c.attrs.rgb ? '#' + c.attrs.rgb.slice(-6).toUpperCase() : '#638EC6';
            out.at = kids(s, 'cfvo').map(readCfvo);
            if (s.attrs.showValue === '0') out.only = true;
        } else if (a.type === 'iconSet') {
            const s = kid(n, 'iconSet');
            out.icons = s.attrs.iconSet || '3TrafficLights1';
            out.at = kids(s, 'cfvo').map(readCfvo);
            if (s.attrs.reverse === '1') out.reverse = true;
            if (s.attrs.showValue === '0') out.only = true;
        } else if (a.type === 'cellIs') {
            out.when = SIGNS[a.operator];
            out.value = f.length > 1 ? f.map(constant) : constant(f[0]);
        } else if (a.type === 'top10') {
            out[a.bottom === '1' ? 'bottom' : 'top'] = Number(a.rank || 10);
            if (a.percent === '1') out.percent = true;
        } else if (a.type === 'aboveAverage') {
            out.average = a.aboveAverage === '0' ? 'below' : 'above';
        } else if (a.type === 'timePeriod') {
            out.date = a.timePeriod;
        } else if (text) {
            Object.assign(out, { when: text, value: a.text });
        } else if (test) {
            out.when = test;
        } else if (a.type === 'duplicateValues' || a.type === 'uniqueValues') {
            out.when = a.type.slice(0, -6);
        } else {
            out.formula = '=' + (f[0] || '');
        }
        if (style) out.style = style;
        if (a.stopIfTrue === '1') out.stop = true;
        return [Number(a.priority || 0), out];
    };

    // ---- validation --------------------------------------------------------------------

    const TYPES = ['whole', 'decimal', 'date', 'time', 'textLength'];
    const validationXml = (sheet, area, rule) => {
        const f = (v) => v instanceof Date ? serial(v, sheet) : String(v).replace(/^=/, '');
        let type = rule.type || 'list', formulas, operator;
        if (rule.list) {
            if (Array.isArray(rule.list)) {
                const text = quote(rule.list.join(','));
                if (text.length > 257 || rule.list.some((x) => String(x).includes(','))) throw new RangeError('validate: a list of over 255 characters, or with commas in it, goes in cells: { list: "Sheet!A1:A9" }');
                formulas = [text];
            } else {
                formulas = [f(rule.list)];
            }
            type = 'list';
        } else if (rule.formula) {
            type = 'custom';
            formulas = [f(rule.formula)];
        } else {
            if (!TYPES.includes(type)) throw new TypeError('validate: type is ' + TYPES.join(', ') + ", not '" + type + "'");
            if (rule.when !== undefined) {
                if (!(rule.when in OPS)) throw new TypeError('validate: when is ' + Object.keys(OPS).join(', '));
                operator = OPS[rule.when];
                formulas = (Array.isArray(rule.value) ? rule.value : [rule.value]).map(f);
            } else {
                const low = rule.min !== undefined, high = rule.max !== undefined;
                if (!low && !high) throw new TypeError('validate: a min, a max, or when with a value is needed');
                operator = low && high ? 'between' : low ? 'greaterThanOrEqual' : 'lessThanOrEqual';
                formulas = low && high ? [f(rule.min), f(rule.max)] : [f(low ? rule.min : rule.max)];
            }
        }
        if (rule.severity && !['stop', 'warning', 'information'].includes(rule.severity)) throw new TypeError("validate: severity is 'stop', 'warning' or 'information'");
        return el('dataValidation', {
            type, errorStyle: rule.severity && rule.severity !== 'stop' ? rule.severity : undefined, operator: operator === 'between' ? undefined : operator, allowBlank: rule.blank === false ? undefined : 1,
            showDropDown: rule.dropdown === false ? 1 : undefined, showInputMessage: 1, showErrorMessage: 1,
            errorTitle: rule.message ? rule.title || 'Not allowed' : undefined, error: rule.message, promptTitle: rule.prompt ? rule.title : undefined, prompt: rule.prompt, sqref: P.areaName(area),
        }, formulas.map((x, i) => el('formula' + (i + 1), {}, toFile(x))));
    };
    const readValidation = (xml, sheet) => {
        const n = parse(xml), a = n.attrs, one = fromFile(kid(n, 'formula1')), two = fromFile(kid(n, 'formula2')), out = { ref: a.sqref || '' };
        const value = (f) => {
            const v = constant(f);
            return a.type === 'date' && typeof v === 'number' ? new Date(Math.round((v - (sheet._book.date1904 ? 24107 : 25569)) * 86400000)) : v;
        };
        if (a.type === 'list') {
            out.list = one !== undefined && /^"/.test(one) ? one.slice(1, -1).replace(/""/g, '"').split(',') : one;
            if (a.showDropDown === '1') out.dropdown = false;
        } else if (a.type === 'custom') {
            out.formula = '=' + one;
        } else if (a.type && a.type !== 'none') {
            out.type = a.type;
            const how = a.operator || 'between';
            if (how === 'between') Object.assign(out, { min: value(one), max: value(two) });
            else if (how === 'greaterThanOrEqual') out.min = value(one);
            else if (how === 'lessThanOrEqual') out.max = value(one);
            else Object.assign(out, { when: SIGNS[how], value: two === undefined ? value(one) : [value(one), value(two)] });
        }
        if (a.error) out.message = a.error;
        if (a.prompt) out.prompt = a.prompt;
        if (a.errorTitle || a.promptTitle) out.title = a.errorTitle || a.promptTitle;
        if (a.errorStyle) out.severity = a.errorStyle;
        if (a.allowBlank !== '1') out.blank = false;
        return out;
    };

    // Those that touch a range; all without one.
    const touches = (sqref, ref) => {
        if (ref === undefined) return true;
        const a = P.needRef(ref);
        return sqref.split(/\s+/).some((r) => {
            const b = P.parseRef(r);
            return b && a.r0 <= b.r1 && b.r0 <= a.r1 && a.c0 <= b.c1 && b.c0 <= a.c1;
        });
    };
    const sqrefOf = (xml) => (/\ssqref="([^"]*)"/.exec(xml) || ['', ''])[1];
    // Extensions without their newer rules of a kind that touch a range.
    const without = (list, kind, ref) => list.map((x) => P.extRules(x, kind, (m) => touches((/sqref>([^<]*)</.exec(m) || ['', ''])[1], ref) ? '' : m)).filter((x) => x);

    const define = (members) => Object.defineProperties(Sheet.prototype, Object.getOwnPropertyDescriptors(members));
    define({
        highlight(ref, rule) {
            const area = P.needRef(ref);
            let last = 0;
            for (const xml of [...this._rules, ...this._ext]) for (const m of xml.matchAll(/\spriority="(\d+)"/g)) last = Math.max(last, Number(m[1]));
            this._rules.push(el('conditionalFormatting', { sqref: P.areaName(area) }, ruleXml(this, area, rule, last + 1)));
            return this;
        },
        get highlights() {
            const all = [];
            for (const xml of this._rules) {
                const n = parse(xml);
                for (const r of kids(n, 'cfRule')) all.push(readRule(n.attrs.sqref || '', r, this._book._styles));
            }
            return all.sort((a, b) => a[0] - b[0]).map((x) => x[1]);
        },
        clearHighlights(ref) {
            this._rules = this._rules.filter((xml) => !touches(sqrefOf(xml), ref));
            this._ext = without(this._ext, 'conditionalFormatting', ref);
            return this;
        },
        validate(ref, rule) {
            this._validations.push(validationXml(this, P.needRef(ref), rule));
            return this;
        },
        get validations() { return this._validations.map((xml) => readValidation(xml, this)); },
        clearValidations(ref) {
            this._validations = this._validations.filter((xml) => !touches(sqrefOf(xml), ref));
            this._ext = without(this._ext, 'dataValidation', ref);
            return this;
        },
    });
})();
