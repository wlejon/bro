// The spreadsheets of Excel 97 to 2003 (.xls) for bro.sheet, and the values and
// formats of those of Excel 5 and 95.

(function () {
    const office = globalThis.__bro_office;
    const P = office.sheetParts;
    const { art } = office;
    const { Workbook } = globalThis.bro.sheet;

    const ERRORS = { 0: '#NULL!', 7: '#DIV/0!', 15: '#VALUE!', 23: '#REF!', 29: '#NAME?', 36: '#NUM!', 42: '#N/A' };
    // The functions by number: a name, and how many arguments one has that always has as many.
    const FUNCTIONS = new Map();
    const functions = (from, list) => list.split(' ').forEach((f, i) => {
        const [name, count] = f.split(':');
        if (name !== '-') FUNCTIONS.set(from + i, { name, count: count === undefined ? undefined : Number(count) });
    });
    functions(0, 'COUNT IF ISNA:1 ISERROR:1 SUM AVERAGE MIN MAX ROW COLUMN NA:0 NPV STDEV DOLLAR FIXED SIN:1 COS:1 TAN:1 ATAN:1 PI:0 SQRT:1 EXP:1 LN:1 LOG10:1 ABS:1 INT:1 SIGN:1 ROUND:2 LOOKUP INDEX REPT:2 MID:3 LEN:1 VALUE:1 TRUE:0 FALSE:0 AND OR NOT:1 MOD:2');
    functions(40, 'DCOUNT:3 DSUM:3 DAVERAGE:3 DMIN:3 DMAX:3 DSTDEV:3 VAR DVAR:3 TEXT:2 LINEST TREND LOGEST GROWTH - - - PV FV NPER PMT RATE MIRR:3 IRR RAND:0 MATCH DATE:3 TIME:3 DAY:1 MONTH:1 YEAR:1 WEEKDAY HOUR:1 MINUTE:1 SECOND:1 NOW:0 AREAS:1 ROWS:1 COLUMNS:1 OFFSET');
    functions(82, 'SEARCH TRANSPOSE:1 - - TYPE:1');
    functions(97, 'ATAN2:2 ASIN:1 ACOS:1 CHOOSE HLOOKUP VLOOKUP - - ISREF:1 - - - LOG - CHAR:1 LOWER:1 UPPER:1 PROPER:1 LEFT RIGHT EXACT:2 TRIM:1 REPLACE:4 SUBSTITUTE CODE:1 - - FIND CELL ISERR:1 ISTEXT:1 ISNUMBER:1 ISBLANK:1 T:1 N:1');
    functions(140, 'DATEVALUE:1 TIMEVALUE:1 SLN:3 SYD:4 DDB - - - INDIRECT');
    functions(162, 'CLEAN:1 MDETERM:1 MINVERSE:1 MMULT:2 - IPMT PPMT COUNTA');
    functions(183, 'PRODUCT FACT:1 - - - - DPRODUCT:3 ISNONTEXT:1 - - STDEVP VARP DSTDEVP:3 DVARP:3 TRUNC ISLOGICAL:1 DCOUNTA:3 - - - - USDOLLAR FINDB SEARCHB REPLACEB:4 LEFTB RIGHTB MIDB:3 LENB:1 ROUNDUP:2 ROUNDDOWN:2 ASC:1 DBCS:1 RANK - - ADDRESS DAYS360 TODAY:0 VDB');
    functions(227, 'MEDIAN SUMPRODUCT SINH:1 COSH:1 TANH:1 ASINH:1 ACOSH:1 ATANH:1 DGET:3 - - - - - - - - INFO:1 - - DB - - - - FREQUENCY:2');
    functions(261, 'ERROR.TYPE:1 - - - - - - - AVEDEV BETADIST GAMMALN:1 BETAINV BINOMDIST:4 CHIDIST:2 CHIINV:2 COMBIN:2 CONFIDENCE:3 CRITBINOM:3 EVEN:1 EXPONDIST:3 FDIST:3 FINV:3 FISHER:1 FISHERINV:1 FLOOR:2 GAMMADIST:4 GAMMAINV:3 CEILING:2 HYPGEOMDIST:4 LOGNORMDIST:3 LOGINV:3 NEGBINOMDIST:3 NORMDIST:4 NORMSDIST:1 NORMINV:3 NORMSINV:1 STANDARDIZE:3 ODD:1 PERMUT:2');
    functions(300, 'POISSON:3 TDIST:3 WEIBULL:4 SUMXMY2:2 SUMX2MY2:2 SUMX2PY2:2 CHITEST:2 CORREL:2 COVAR:2 FORECAST:3 FTEST:2 INTERCEPT:2 PEARSON:2 RSQ:2 STEYX:2 SLOPE:2 TTEST:4 PROB DEVSQ GEOMEAN HARMEAN SUMSQ KURT SKEW ZTEST LARGE:2 SMALL:2 QUARTILE:2 PERCENTILE:2 PERCENTRANK MODE TRIMMEAN:2 TINV:2');
    functions(336, 'CONCATENATE POWER:2 - - - - RADIANS:1 DEGREES:1 SUBTOTAL SUMIF COUNTIF:2 COUNTBLANK:1 - - ISPMT:4 DATEDIF:3 DATESTRING:1 NUMBERSTRING:2 ROMAN - - - GETPIVOTDATA HYPERLINK PHONETIC:1 AVERAGEA MAXA MINA STDEVPA VARPA STDEVA VARA');
    const OPERATORS = { 3: '+', 4: '-', 5: '*', 6: '/', 7: '^', 8: '&', 9: '<', 10: '<=', 11: '=', 12: '>=', 13: '>', 14: '<>', 15: ' ', 16: ',', 17: ':' };
    const PALETTE = ('000000 FFFFFF FF0000 00FF00 0000FF FFFF00 FF00FF 00FFFF 800000 008000 000080 808000 800080 008080 C0C0C0 808080 9999FF 993366 FFFFCC CCFFFF 660066 FF8080 0066CC CCCCFF 000080 FF00FF FFFF00 00FFFF 800080 800000 008080 0000FF '
        + '00CCFF CCFFFF CCFFCC FFFF99 99CCFF FF99CC CC99FF FFCC99 3366FF 33CCCC 99CC00 FFCC00 FF9900 FF6600 666699 969696 003366 339966 003300 333300 993300 993366 333399 333333').split(' ');
    const BORDERS = [null, 'thin', 'medium', 'dashed', 'dotted', 'thick', 'double', 'hair', 'mediumDashed', 'dashDot', 'mediumDashDot', 'dashDotDot', 'mediumDashDotDot', 'slantDashDot'];
    const ALIGN = [undefined, 'left', 'center', 'right', 'fill', 'justify', 'centerContinuous', 'distributed'], VALIGN = ['top', 'middle', undefined, 'justify', 'distributed'];

    class Reader {
        constructor(bytes, name) {
            this.b = bytes;
            this.v = art.viewOf(bytes);
            this.codePage = 1252;
            this.tabs = [];
            this.fonts = [];
            this.formats = new Map();
            this.xfs = [];
            this.palette = PALETTE.slice();
            this.strings = [];
            this.books = [];      // the workbooks formulas refer to: { self, addin, names }
            this.externs = [];
            this.names = [];
            this.drawings = [];
            this.active = 0;
            this.date1904 = false;
            this.wide = name === 'Workbook';
        }
        u8(at) { return this.b[at]; }
        u16(at) { return this.v.getUint16(at, true); }
        i16(at) { return this.v.getInt16(at, true); }
        u32(at) { return this.v.getUint32(at, true); }
        // The records of a part from its BOF to its EOF, without those of a chart in it.
        *records(from) {
            const end = this.b.length;
            let at = from, depth = 0, last = null;
            while (at + 4 <= end) {
                const type = this.u16(at), a = at + 4, z = Math.min(end, a + this.u16(at + 2));
                at = z;
                if (type === 0x3C) {
                    if (last) last.parts.push([a, z]);
                    continue;
                }
                if (last) yield last;
                last = null;
                if (type === 0x809) depth++;
                if (type === 0x0A && --depth <= 0) return;
                if (depth <= 1) last = { type, at: a, to: z, parts: [[a, z]] };
            }
            if (last) yield last;
        }
        chars(at, count, wide) {
            if (!wide) return office.latin(this.b, at, at + count);
            let out = '';
            for (let i = 0; i < count && at + i * 2 + 2 <= this.b.length; i++) out += String.fromCharCode(this.u16(at + i * 2));
            return out;
        }
        // Text of `count` characters, with the byte before it that says how wide they
        // are in Excel 97's files: [text, end].
        text(at, count) {
            if (!this.wide) return [office.fromCodePage(this.chars(at, count, false), this.codePage), at + count];
            const wide = this.u8(at) & 1;
            return [this.chars(at + 1, count, wide), at + 1 + count * (wide ? 2 : 1)];
        }
        // As text(), where looks and readings may come between.
        rich(at, count) {
            if (!this.wide) return this.text(at, count);
            const flags = this.u8(at), wide = flags & 1, runs = flags & 8 ? this.u16(at + 1) : 0, more = flags & 4 ? this.u32(at + (flags & 8 ? 3 : 1)) : 0;
            const from = at + 1 + (flags & 8 ? 2 : 0) + (flags & 4 ? 4 : 0), to = from + count * (wide ? 2 : 1);
            return [this.chars(from, count, wide), to + runs * 4 + more];
        }

        // ---- the workbook --------------------------------------------------------------------

        // The shared strings, which go on from record to record even inside a word.
        readStrings(r) {
            const { parts } = r;
            let i = 0, at = parts[0][0] + 8, end = parts[0][1];
            const next = () => {
                if (++i >= parts.length) return false;
                [at, end] = parts[i];
                return true;
            };
            const byte = () => {
                while (at >= end) if (!next()) return 0;
                return this.b[at++];
            };
            const skip = (n) => {
                while (n > 0) {
                    const k = Math.min(n, end - at);
                    at += k;
                    n -= k;
                    if (n > 0 && !next()) return;
                }
            };
            for (let n = this.u32(parts[0][0] + 4); n > 0 && (at < end || i + 1 < parts.length); n--) {
                let count = byte() | byte() << 8, out = '';
                const flags = byte(), runs = flags & 8 ? byte() | byte() << 8 : 0, more = flags & 4 ? (byte() | byte() << 8 | byte() << 16 | byte() << 24) >>> 0 : 0;
                let wide = flags & 1;
                while (count > 0) {
                    const k = Math.min(count, Math.floor((end - at) / (wide ? 2 : 1)));
                    out += this.chars(at, k, wide);
                    at += k * (wide ? 2 : 1);
                    count -= k;
                    if (count > 0) {
                        if (!next()) break;
                        wide = this.b[at++] & 1;
                    }
                }
                skip(runs * 4 + more);
                this.strings.push(out);
            }
        }
        color(i) {
            if (i >= 64) return undefined;
            return '#' + this.palette[i < 8 ? i : i - 8];
        }
        readGlobals() {
            for (const r of this.records(0)) {
                const a = r.at;
                switch (r.type) {
                    case 0x809: this.wide = this.u16(a) === 0x600; break;
                    case 0x2F: throw new Error('bro.sheet.open: the file is encrypted with a password');
                    case 0x42: this.codePage = this.u16(a) === 0x8001 || this.u16(a) === 1200 ? 1252 : this.u16(a) === 0x8000 ? 10000 : this.u16(a); break;
                    case 0x22: this.date1904 = this.u16(a) === 1; break;
                    case 0x3D: this.active = this.u16(a + 10); break;
                    case 0x85: this.tabs.push({ at: this.u32(a), state: ['visible', 'hidden', 'veryHidden'][this.u8(a + 4) & 3] || 'visible', cells: this.u8(a + 5) === 0, name: this.text(a + 7, this.u8(a + 6))[0] }); break;
                    case 0x31: {
                        const flags = this.u16(a + 2), line = this.u8(a + 10), script = this.u16(a + 8);
                        const f = { size: this.u16(a) / 20, font: this.text(a + 15, this.u8(a + 14))[0], icv: this.u16(a + 4) };
                        if (this.u16(a + 6) >= 600) f.bold = true;
                        if (flags & 2) f.italic = true;
                        if (flags & 8) f.strike = true;
                        if (line) f.underline = { 2: 'double', 33: 'singleAccounting', 34: 'doubleAccounting' }[line] || true;
                        if (script === 1 || script === 2) f.script = script === 1 ? 'super' : 'sub';
                        this.fonts.push(f);
                        if (this.fonts.length === 4) this.fonts.push(f);  // there is no font 4
                        break;
                    }
                    case 0x41E: this.formats.set(this.u16(a), this.wide ? this.text(a + 4, this.u16(a + 2))[0] : this.text(a + 3, this.u8(a + 2))[0]); break;
                    case 0xE0: this.xfs.push(a); break;
                    case 0x92: for (let i = 0, n = Math.min(56, this.u16(a)); i < n; i++) this.palette[i] = [0, 1, 2].map((k) => this.u8(a + 2 + i * 4 + k).toString(16).padStart(2, '0')).join('').toUpperCase(); break;
                    case 0xFC: this.readStrings(r); break;
                    case 0x1AE: {
                        const kind = this.u16(a + 2);
                        this.books.push({ self: r.to - a === 4 && kind === 0x401, addin: r.to - a === 4 && kind === 0x3A01, names: [] });
                        break;
                    }
                    case 0x23: if (this.books.length) this.books[this.books.length - 1].names.push(this.text(a + 7, this.u8(a + 6))[0]); break;
                    case 0x17: if (this.wide) for (let at = a + 2; at + 6 <= r.to; at += 6) this.externs.push({ book: this.u16(at), first: this.i16(at + 2), last: this.i16(at + 4) }); break;
                    case 0x18: this.names.push(this.wide ? this.readName(a) : { name: '' }); break;
                    case 0xEB: this.drawings.push(...r.parts); break;
                }
            }
        }
        readName(a) {
            const flags = this.u16(a), count = this.u8(a + 3), size = this.u16(a + 4), [text, at] = this.text(a + 14, count);
            const name = flags & 0x20 ? { 0: 'Consolidate_Area', 6: 'Print_Area', 7: 'Print_Titles', 13: '_FilterDatabase' }[text.charCodeAt(0)] : text;
            return { name: flags & 0x20 ? (name ? '_xlnm.' + name : '') : text, tab: this.u16(a + 8) - 1, hidden: !!(flags & 1), code: !!(flags & 0x0E), at, size };
        }
        style(a, base) {
            const font = this.u16(a), f = this.fonts[font] || base, s = {}, format = this.u16(a + 2), guard = this.u16(a + 4), code = this.formats.has(format) ? this.formats.get(format) : P.BUILTIN[format];
            for (const k of ['bold', 'italic', 'strike', 'underline', 'script']) if (f[k]) s[k] = f[k];
            if (f.font && f.font !== base.font) s.font = f.font;
            if (f.size && f.size !== base.size) s.size = f.size;
            if (f.icv !== base.icv && this.color(f.icv)) s.color = this.color(f.icv);
            if (code && !/^general$/i.test(code)) s.format = code;
            if (!(guard & 1)) s.locked = false;
            if (guard & 2) s.hidden = true;
            const place = this.u8(a + 6), align = ALIGN[place & 7], valign = VALIGN[place >> 4 & 7];
            if (align) s.align = align;
            if (valign) s.valign = valign;
            if (place & 8) s.wrap = true;
            if (!this.wide) return s;
            const more = this.u8(a + 8), one = this.u32(a + 10), two = this.u32(a + 14), fill = this.u16(a + 18), border = {};
            if (this.u8(a + 7)) s.rotate = this.u8(a + 7);
            if (more & 15) s.indent = more & 15;
            if (more & 16) s.shrink = true;
            for (const [side, kind, icv] of [['left', one & 15, one >> 16 & 127], ['right', one >> 4 & 15, one >> 23 & 127], ['top', one >> 8 & 15, two & 127], ['bottom', one >> 12 & 15, two >> 7 & 127]])
                if (BORDERS[kind]) border[side] = this.color(icv) ? { style: BORDERS[kind], color: this.color(icv) } : { style: BORDERS[kind] };
            if (Object.keys(border).length) s.border = border;
            if (two >>> 26 && this.color(fill & 127)) s.fill = this.color(fill & 127);
            return s;
        }

        // ---- formulas --------------------------------------------------------------------------

        sheetsOf(index) {
            const x = this.externs[index], tabs = x && this.books[x.book] && this.books[x.book].self ? [this.tabs[x.first], this.tabs[x.last]] : null;
            if (!tabs) throw new Error('a reference to another file');
            if (!tabs[0] || !tabs[1] || !tabs[0].cells || !tabs[1].cells) return null;
            const [a, b] = tabs.map((t) => t.name);
            if (a === b) return P.quoteSheet(a) + '!';
            return (P.quoteSheet(a) === a && P.quoteSheet(b) === b ? a + ':' + b : "'" + (a + ':' + b).replace(/'/g, "''") + "'") + '!';
        }
        // The formula whose tokens are the `size` bytes at `from`, for the cell r, c.
        formula(from, size, r = 0, c = 0) {
            const stack = [], end = from + size;
            let at = from, tail = end;  // the constants of arrays come after the tokens
            const pop = (n) => stack.splice(Math.max(0, stack.length - n));
            const cell = (row, col, near) => {
                const flags = this.u16(col), byRow = flags & 0x8000, byCol = flags & 0x4000;
                const y = near && byRow ? (r + this.i16(row)) & 0xFFFF : this.u16(row), x = near && byCol ? (c + (flags << 24 >> 24)) & 0xFF : flags & 0xFF;
                return { x, y, text: (byCol ? '' : '$') + P.colName(x) + (byRow ? '' : '$') + (y + 1), col: (byCol ? '' : '$') + P.colName(x), row: (byRow ? '' : '$') + (y + 1) };
            };
            const area = (a, near) => {
                const p = cell(a, a + 4, near), q = cell(a + 2, a + 6, near);
                if (p.y === 0 && q.y === 65535) return p.col + ':' + q.col;  // whole columns, of any height
                if (p.x === 0 && q.x === 255) return p.row + ':' + q.row;
                return p.text + ':' + q.text;
            };
            const constant = () => {
                const cols = this.u8(tail) + 1, rows = this.u16(tail + 1) + 1, lines = [];
                tail += 3;
                for (let i = 0; i < rows; i++) {
                    const line = [];
                    for (let k = 0; k < cols; k++) {
                        const kind = this.u8(tail);
                        if (kind === 2) {
                            const [text, to] = this.text(tail + 3, this.u16(tail + 1));
                            line.push('"' + text.replace(/"/g, '""') + '"');
                            tail = to;
                            continue;
                        }
                        line.push(kind === 1 ? String(this.v.getFloat64(tail + 1, true)) : kind === 4 ? (this.u8(tail + 1) ? 'TRUE' : 'FALSE') : kind === 16 ? ERRORS[this.u8(tail + 1)] || '#N/A' : '""');
                        tail += 9;
                    }
                    lines.push(line.join(','));
                }
                return '{' + lines.join(';') + '}';
            };
            const call = (id, args) => {
                if (id === 255) return args[0].replace(/^'|'$/g, '') + '(' + args.slice(1).join(',') + ')';
                const f = FUNCTIONS.get(id);
                if (!f) throw new Error('a function of macros');
                return f.name + '(' + args.join(',') + ')';
            };
            while (at < end) {
                const t = this.u8(at++), kind = t < 0x20 ? t : (t & 0x1F) | 0x20;
                if (OPERATORS[t]) {
                    const [a, b] = pop(2);
                    stack.push(a + OPERATORS[t] + b);
                    continue;
                }
                switch (kind) {
                    case 0x12: stack.push('+' + pop(1)[0]); break;
                    case 0x13: stack.push('-' + pop(1)[0]); break;
                    case 0x14: stack.push(pop(1)[0] + '%'); break;
                    case 0x15: stack.push('(' + pop(1)[0] + ')'); break;
                    case 0x16: stack.push(''); break;
                    case 0x17: {
                        const [text, to] = this.text(at + 1, this.u8(at));
                        stack.push('"' + text.replace(/"/g, '""') + '"');
                        at = to;
                        break;
                    }
                    case 0x19: {
                        const what = this.u8(at), n = this.u16(at + 1);
                        at += 3 + (what & 4 ? (n + 1) * 2 : 0);
                        if (what & 0x10) stack.push('SUM(' + pop(1)[0] + ')');
                        break;
                    }
                    case 0x1C: stack.push(ERRORS[this.u8(at++)] || '#N/A'); break;
                    case 0x1D: stack.push(this.u8(at++) ? 'TRUE' : 'FALSE'); break;
                    case 0x1E: stack.push(String(this.u16(at))); at += 2; break;
                    case 0x1F: stack.push(String(this.v.getFloat64(at, true)).replace('e', 'E')); at += 8; break;
                    case 0x20: stack.push(constant()); at += 7; break;
                    case 0x21: {
                        const f = FUNCTIONS.get(this.u16(at));
                        if (!f || f.count === undefined) throw new Error('a function of macros');
                        stack.push(call(this.u16(at), pop(f.count)));
                        at += 2;
                        break;
                    }
                    case 0x22: stack.push(call(this.u16(at + 1) & 0x7FFF, pop(this.u8(at) & 0x7F))); at += 3; break;
                    case 0x23: {
                        const n = this.names[this.u16(at) - 1];
                        if (!n || !n.name) throw new Error('a name that is not there');
                        stack.push(n.name);
                        at += 4;
                        break;
                    }
                    case 0x24: stack.push(cell(at, at + 2).text); at += 4; break;
                    case 0x25: stack.push(area(at)); at += 8; break;
                    case 0x26: case 0x27: case 0x28: at += 6; break;
                    case 0x29: case 0x2E: case 0x2F: at += 2; break;
                    case 0x2A: stack.push('#REF!'); at += 4; break;
                    case 0x2B: stack.push('#REF!'); at += 8; break;
                    case 0x2C: stack.push(cell(at, at + 2, true).text); at += 4; break;
                    case 0x2D: stack.push(area(at, true)); at += 8; break;
                    case 0x39: {
                        const x = this.externs[this.u16(at)], book = x && this.books[x.book], i = this.u16(at + 2) - 1, name = book && (book.self ? (this.names[i] || {}).name : book.addin ? book.names[i] : null);
                        if (!name) throw new Error('a name of another file');
                        stack.push(name);
                        at += 6;
                        break;
                    }
                    case 0x3A: case 0x3B: {
                        const on = this.sheetsOf(this.u16(at));
                        stack.push(on === null ? '#REF!' : on + (kind === 0x3A ? cell(at + 2, at + 4).text : area(at + 2)));
                        at += kind === 0x3A ? 6 : 10;
                        break;
                    }
                    case 0x3C: stack.push('#REF!'); at += 6; break;
                    case 0x3D: stack.push('#REF!'); at += 10; break;
                    default: throw new Error('a token that is not known');
                }
            }
            if (stack.length !== 1 || !stack[0]) throw new Error('a formula cut short');
            return office.formulaFromFile(stack[0]);
        }

        // ---- a sheet -----------------------------------------------------------------------------

        readSheet(book, sheet, tab, styles) {
            const rows = new Map(), formulas = [], shared = new Map(), arrays = new Map(), cells = book._cells, index = sheet._index, drawn = [];
            let last = null, frozen = false, pane = null, filter = false;
            const put = (r, c, xf, value) => {
                let row = rows.get(r);
                if (!row) rows.set(r, row = { values: [], styles: [] });
                if (value !== undefined) row.values[c] = value;
                if (xf !== undefined) row.styles[c] = styles(xf);
            };
            const rk = (at) => {
                const n = this.v.getInt32(at, true);
                let x;
                if (n & 2) x = n >> 2;
                else {
                    const v = new DataView(new ArrayBuffer(8));
                    v.setUint32(4, n & ~3, true);
                    x = v.getFloat64(0, true);
                }
                return n & 1 ? x / 100 : x;
            };
            for (const x of this.records(tab.at)) {
                const a = x.at, r = x.to - a >= 6 ? this.u16(a) : 0, c = x.to - a >= 6 ? this.u16(a + 2) : 0, xf = x.to - a >= 6 ? this.u16(a + 4) : 0;
                switch (x.type) {
                    case 0x201: put(r, c, xf); break;
                    case 0xBE: for (let at = a + 4, i = c; at + 2 < x.to; at += 2, i++) put(r, i, this.u16(at)); break;
                    case 0x203: put(r, c, xf, this.v.getFloat64(a + 6, true)); break;
                    case 0x27E: put(r, c, xf, rk(a + 6)); break;
                    case 0xBD: for (let at = a + 4, i = c; at + 6 < x.to; at += 6, i++) put(r, i, this.u16(at), rk(at + 2)); break;
                    case 0xFD: put(r, c, xf, { text: this.strings[this.u32(a + 6)] || '' }); break;
                    case 0x204: case 0xD6: put(r, c, xf, { text: this.rich(a + 8, this.u16(a + 6))[0] }); break;
                    case 0x205: put(r, c, xf, this.u8(a + 7) ? { error: ERRORS[this.u8(a + 6)] || '#N/A' } : this.u8(a + 6) !== 0); break;
                    case 0x06: case 0x206: case 0x406: {
                        const special = this.u16(a + 12) === 0xFFFF, kind = this.u8(a + 6);
                        put(r, c, xf, !special ? this.v.getFloat64(a + 6, true) : kind === 1 ? this.u8(a + 8) !== 0 : kind === 2 ? { error: ERRORS[this.u8(a + 8)] || '#N/A' } : { text: '' });
                        last = { r, c, at: a + 22, size: this.u16(a + 20) };
                        if (this.wide) formulas.push(last);
                        break;
                    }
                    case 0x207: if (last) put(last.r, last.c, undefined, { text: this.rich(a + 2, this.u16(a))[0] }); break;
                    case 0x4BC: for (const key of [r + ' ' + this.u8(a + 4), ...(last ? [last.r + ' ' + last.c] : [])]) shared.set(key, { at: a + 10, size: this.u16(a + 8) }); break;
                    case 0x221: arrays.set(r + ' ' + this.u8(a + 4), { at: a + 14, size: this.u16(a + 12), area: { r0: r, r1: this.u16(a + 2), c0: this.u8(a + 4), c1: this.u8(a + 5) } }); break;
                    case 0x208: {
                        const flags = this.u16(a + 12), info = {};
                        if (flags & 0x40) info.height = (this.u16(a + 6) & 0x7FFF) / 20;
                        if (flags & 0x20) info.hidden = true;
                        if (info.height || info.hidden) cells.setRow(index, r, info);
                        break;
                    }
                    case 0x7D: {
                        const o = { width: Math.round(this.u16(a + 4) / 2.56) / 100 }, id = styles(this.u16(a + 6));
                        if (this.u16(a + 8) & 1) o.hidden = true;
                        if (id) o.style = id;
                        for (let i = r; i <= Math.min(255, c); i++) {
                            sheet._cols.set(i, { ...o });
                            if (id) cells.setColumnStyle(index, i, id);
                        }
                        break;
                    }
                    case 0xE5: for (const [from, to] of x.parts) for (let at = from + 2; at + 8 <= to; at += 8) sheet._merges.push({ r0: this.u16(at), r1: this.u16(at + 2), c0: this.u16(at + 4), c1: this.u16(at + 6) }); break;
                    case 0x1B8: this.readLink(sheet, x); break;
                    case 0x23E: {
                        const flags = this.u16(a);
                        frozen = !!(flags & 8);
                        sheet.gridLines = !!(flags & 2);
                        break;
                    }
                    case 0x41: pane = { c: this.u16(a), r: this.u16(a + 2) }; break;
                    case 0xA0: if (this.u16(a + 2)) sheet.zoom = Math.round(this.u16(a) / this.u16(a + 2) * 100); break;
                    case 0x9D: filter = this.u16(a) > 0; break;
                    case 0xEC: drawn.push(...x.parts); break;
                }
            }
            if (frozen && pane && (pane.r || pane.c)) sheet._frozen = pane;
            sheet.state = tab.state;
            for (const [r, row] of rows) {
                const from = row.styles.findIndex((s) => s !== undefined), list = row.styles.slice(from);
                cells.setRows(index, r, from, [Array.from(list, (_, i) => row.values[from + i] === undefined ? null : row.values[from + i])], false);
                for (let i = 0; i < list.length;) {
                    let to = i;
                    while (to + 1 < list.length && list[to + 1] === list[i]) to++;
                    if (list[i]) cells.setStyle(index, r, from + i, r, from + to, list[i]);
                    i = to + 1;
                }
            }
            if (drawn.length) this.readPictures(sheet, drawn);
            return () => {  // when every sheet and name is there
                const done = this.names.find((n) => n.name === '_xlnm._FilterDatabase' && this.tabs[n.tab] === tab);
                for (const f of formulas) {
                    try {
                        if (f.size === 5 && this.u8(f.at) === 1) {  // a formula many cells share, or an array's
                            const key = this.u16(f.at + 1) + ' ' + this.u16(f.at + 3), whole = arrays.get(key), one = shared.get(key);
                            if (whole && key === f.r + ' ' + f.c) cells.set(index, f.r, f.c, { formula: this.formula(whole.at, whole.size, f.r, f.c), range: P.areaName(whole.area) }, true);
                            else if (one && !whole) cells.set(index, f.r, f.c, { formula: this.formula(one.at, one.size, f.r, f.c) }, true);
                        } else {
                            cells.set(index, f.r, f.c, { formula: this.formula(f.at, f.size, f.r, f.c) }, true);
                        }
                    } catch {
                        continue;  // it needs another file or a macro: the value stays
                    }
                }
                if (filter && done && done.size && (this.u8(done.at) & 0x1F) === 0x1B) {  // it is one area
                    const ref = this.formula(done.at, done.size).replace(/^.*!/, '').replace(/\$/g, '');
                    if (P.parseRef(ref)) sheet.filter(ref);
                }
            };
        }
        readLink(sheet, x) {
            const a = x.at, flags = this.u32(a + 28);
            let at = a + 32, link = '';
            const text = () => {
                const n = this.u32(at), t = this.chars(at + 4, Math.min(n, (x.to - at) >> 1), true).replace(/\0[^]*$/, '');
                at += 4 + n * 2;
                return t;
            };
            if (flags & 0x10) text();
            if (flags & 0x80) text();
            if (flags & 1 && flags & 0x100) link = text();
            else if (flags & 1) {
                const kind = this.u32(at);
                at += 16;
                if (kind === 0x79EAC9E0) {
                    const n = this.u32(at);
                    link = this.chars(at + 4, Math.min(n, x.to - at) >> 1, true).replace(/\0[^]*$/, '');
                    at += 4 + n;
                } else if (kind === 0x303) {
                    const up = this.u16(at), n = this.u32(at + 2);
                    link = '../'.repeat(up) + office.fromCodePage(this.chars(at + 6, n, false), this.codePage).replace(/\0[^]*$/, '').replace(/\\/g, '/');
                    at += 6 + n + 24;
                    const more = this.u32(at);
                    if (more > 6) link = '../'.repeat(up) + this.chars(at + 10, this.u32(at + 4) >> 1, true).replace(/\\/g, '/');
                    at += 4 + more;
                } else return;
            }
            if (flags & 8 && at + 4 <= x.to) link += '#' + text();
            if (link) for (let r = this.u16(a); r <= Math.min(this.u16(a + 2), this.u16(a) + 1000); r++) for (let c = this.u16(a + 4); c <= Math.min(255, this.u16(a + 6)); c++) sheet._links.set(P.refName(r, c), link);
        }
        together(parts) {
            const out = new Uint8Array(parts.reduce((n, [a, z]) => n + z - a, 0));
            let at = 0;
            for (const [a, z] of parts) {
                out.set(this.b.subarray(a, z), at);
                at += z - a;
            }
            return out;
        }
        readPictures(sheet, parts) {
            if (!this.pictures) {
                const all = this.together(this.drawings);
                this.pictures = art.pictures(all, art.records(all, 0, all.length), null);
            }
            const b = this.together(parts), v = art.viewOf(b), cells = sheet._book._cells;
            const wide = (c) => ((sheet._cols.get(c) || {}).width === undefined ? 9.14 : sheet._cols.get(c).width) * 7, high = (r) => (cells.row(sheet._index, r).height || 15) / 0.75;
            for (const shape of art.within(art.records(b, 0, b.length), 0xF004)) {
                const at = (shape.kids || []).find((k) => k.type === 0xF010), n = art.shapeProperties(b, shape).get(260), bytes = n ? this.pictures[n - 1] : null;
                if (!at || at.to - at.from < 18 || !bytes || !office.imageInfo(bytes)) continue;
                const [c0, dx0, r0, dy0, c1, dx1, r1, dy1] = Array.from({ length: 8 }, (_, i) => v.getUint16(at.from + 2 + i * 2, true));
                let width = wide(c1) * dx1 / 1024 - wide(c0) * dx0 / 1024, height = high(r1) * dy1 / 256 - high(r0) * dy0 / 256;
                for (let c = c0; c < Math.min(256, c1); c++) width += wide(c);
                for (let r = r0; r < Math.min(65536, r1); r++) height += high(r);
                sheet.image(P.refName(r0, c0), bytes, width > 0 && height > 0 ? { width: Math.round(width), height: Math.round(height) } : {});
            }
        }
        read(properties) {
            this.readGlobals();
            const book = new Workbook({ date1904: this.date1904 }), base = this.fonts[0] || { font: 'Arial', size: 10 }, ids = new Map();
            book._styles.base = { font: base.font || 'Arial', size: base.size || 10 };
            const normal = this.xfs.length ? this.style(this.xfs[0], base) : {};
            const styles = (xf) => {
                if (xf === undefined) return undefined;
                if (!ids.has(xf)) {
                    const s = this.xfs[xf] === undefined ? {} : this.style(this.xfs[xf], base);
                    if (s.locked === false && normal.locked === false) delete s.locked;
                    ids.set(xf, book._styles.add(P.checkStyle(s)));
                }
                return ids.get(xf);
            };
            this.xfs.forEach((_, i) => styles(i));
            book._sync();
            const own = new Map();
            for (const t of this.tabs) if (t.cells) own.set(t, book.add(t.name));
            if (!own.size) throw new Error('bro.sheet.open: the file has no sheets');
            const finish = [...own].map(([t, s]) => this.readSheet(book, s, t, styles));
            for (const n of this.names) {
                if (!n.name || !n.size || n.code || n.hidden || n.name === '_xlnm._FilterDatabase') continue;
                try {
                    const text = this.formula(n.at, n.size), on = this.tabs[n.tab];
                    if (n.tab < 0) book.define(n.name, text);
                    else if (own.has(on)) book._cells.setNames([...book._cells.getNames(), { name: n.name, text, sheet: own.get(on)._index }]);
                } catch {
                    continue;  // one of another file
                }
            }
            for (const f of finish) f();
            const active = own.get(this.tabs[this.active]);
            if (active) book.active = active;
            book.properties = properties;
            book._stale = true;
            return book;
        }
    }

    office.addFormat('sheet', {
        ext: ['xls', 'xlt'], is: (p) => !!p.compound && (p.compound.has('Workbook') || p.compound.has('Book')),
        read(p) {
            const name = p.compound.has('Workbook') ? 'Workbook' : 'Book';
            return office.readingOld('bro.sheet.open', () => new Reader(p.compound.read(name), name).read(p.compound.properties()));
        },
    });
    office.openFormats('sheet', ['xlsx', 'xlsm', 'csv', 'tsv']);  // this is the last of them
})();
