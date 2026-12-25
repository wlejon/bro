// Markdown (CommonMark with GitHub's tables, strikes and footnotes), HTML and plain
// text for bro.doc, and documents printed to PDF.

(function () {
    const office = globalThis.__bro_office;
    const doc = globalThis.bro.doc;
    const { runsOf, blocksOf } = office.doc;
    const { points } = office;
    const encode = (s) => new globalThis.TextEncoder().encode(s);

    // ---- inline text in ------------------------------------------------------------------

    const PUNCT = /[!-/:-@[-`{-~]/;
    const unescape = (s) => entities(s.replace(/\\([!-/:-@[-`{-~])/g, '$1'));
    const entities = (s) => /&[#\w]+;/.test(s) ? s.replace(/&(#x[0-9a-f]+|#\d+|\w+);/gi, (m) => {
        const t = office.parseHtml('<p>' + m + '</p>'), p = office.textOf(t);
        return p.trim() === '' && m !== '&nbsp;' ? m : p;
    }) : s;

    const formula = (latex, display) => {
        const { tree } = office.math.formula({ latex: latex.trim(), display }), math = office.math.toMathML(tree, display);
        return { math, text: office.math.plain({ math }), ...(display ? { display } : {}) };
    };
    // Runs from a line of Markdown. `refs`: link definitions and footnotes.
    const inline = (text, refs, base = {}) => {
        const parts = [];  // runs, and the marks that may turn out to be emphasis
        let plain = '';
        const flush = () => {
            if (plain) parts.push({ run: { ...base, text: entities(plain) } });
            plain = '';
        };
        const bracket = (from) => {  // the place of the ']' that closes text[from]
            for (let i = from, depth = 0; i < text.length; i++) {
                if (text[i] === '\\') i++;
                else if (text[i] === '`') {
                    const n = /^`+/.exec(text.slice(i))[0], end = text.indexOf(n, i + n.length);
                    if (end > 0) i = end + n.length - 1;
                } else if (text[i] === '[') depth++;
                else if (text[i] === ']' && --depth === 0) return i;
            }
            return -1;
        };
        let i = 0;
        while (i < text.length) {
            const c = text[i], rest = text.slice(i);
            let m;
            if (c === '\\' && i + 1 < text.length) {
                if (text[i + 1] === '\n') plain += '\n';
                else if (PUNCT.test(text[i + 1])) {
                    flush();  // so that an entity is not made of it
                    parts.push({ run: { ...base, text: text[i + 1] } });
                } else plain += c + text[i + 1];
                i += 2;
            } else if (c === '`') {
                const n = /^`+/.exec(rest)[0];
                let end = i + n.length;
                for (;;) {
                    end = text.indexOf(n, end);
                    if (end < 0 || (text[end + n.length] !== '`' && text[end - 1] !== '`')) break;
                    end += /^`+/.exec(text.slice(end))[0].length;
                }
                if (end < 0) {
                    plain += n;
                    i += n.length;
                    continue;
                }
                flush();
                const code = text.slice(i + n.length, end).replace(/\n/g, ' ');
                parts.push({ run: { ...base, code: true, text: /^ .*[^ ].* $/.test(code) ? code.slice(1, -1) : code } });
                i = end + n.length;
            } else if (c === '$' && ((m = /^\$\$((?:\\[^]|[^$\\])+)\$\$/.exec(rest)) || ((m = /^\$(?!\s)((?:\\[^]|[^$\\])+)\$(?!\d)/.exec(rest)) && !/\s$/.test(m[1])))) {
                flush();
                parts.push({ run: { ...base, ...formula(m[1], m[0].startsWith('$$')) } });
                i += m[0].length;
            } else if (c === '<' && (m = /^<([a-z][a-z0-9+.-]{1,31}:[^\s<>]*|[\w.!#$%&'*+/=?^`{|}~-]+@[\w.-]+)>/i.exec(rest))) {
                flush();
                parts.push({ run: { ...base, text: m[1], link: /^[a-z][a-z0-9+.-]+:/i.test(m[1]) ? m[1] : 'mailto:' + m[1] } });
                i += m[0].length;
            } else if (c === '<' && (m = /^<br\s*\/?>/i.exec(rest))) {
                plain += '\n';
                i += m[0].length;
            } else if (c === '<' && (m = /^<(sub|sup|u|kbd|mark|ins|del|s|b|i|em|strong|code|span|a)(\s[^<>]*)?>[^]*?<\/\1>/i.exec(rest))) {
                flush();
                for (const b of doc.fromHTML('<p>' + m[0] + '</p>')) for (const r of b.runs || []) parts.push({ run: { ...base, ...r } });
                i += m[0].length;
            } else if (c === '<' && (m = /^<(?:!--[^]*?--|\/?[a-z][^<>]*)>/i.exec(rest))) {
                i += m[0].length;
            } else if (c === '[' && (m = /^\[\^([^\]\s]+)\]/.exec(rest)) && refs.notes.has(m[1].toLowerCase())) {
                flush();
                parts.push({ run: { note: inline(refs.notes.get(m[1].toLowerCase()), { ...refs, notes: new Map() }) } });
                i += m[0].length;
            } else if (c === '[' || (c === '!' && text[i + 1] === '[')) {
                const open = c === '!' ? i + 1 : i, close = bracket(open), after = close < 0 ? '' : text.slice(close + 1);
                let to = null, end = 0;
                if (close > 0 && (m = /^\(\s*(?:<([^<>\n]*)>|((?:[^\s()\\]|\\.|\((?:[^\s()\\]|\\.)*\))*))(?:\s+(?:"(?:[^"\\]|\\.)*"|'(?:[^'\\]|\\.)*'))?\s*\)/.exec(after))) {
                    to = unescape(m[1] !== undefined ? m[1] : m[2]);
                    end = close + 1 + m[0].length;
                } else if (close > 0) {
                    m = /^\[([^\]]*)\]/.exec(after);
                    const key = (m && m[1] ? m[1] : text.slice(open + 1, close)).trim().toLowerCase().replace(/\s+/g, ' ');
                    if (refs.links.has(key)) {
                        to = refs.links.get(key);
                        end = close + 1 + (m ? m[0].length : 0);
                    }
                }
                if (to === null) {
                    plain += c;
                    i++;
                    continue;
                }
                flush();
                const label = text.slice(open + 1, close);
                if (c === '!') {
                    const alt = inline(label, refs).map((r) => r.text || '').join(''), file = !/^(data:|[a-z][a-z0-9+.-]+:|[\\/])/i.test(to) && refs.base ? refs.base.replace(/[\\/]$/, '') + '/' + to : to;
                    parts.push({ run: /^https?:/i.test(to) ? { ...base, text: alt || to, link: to } : { ...(base.link ? { link: base.link } : {}), image: file, ...(alt ? { alt } : {}) } });
                } else {
                    for (const r of inline(label, refs, { ...base, link: to })) parts.push({ run: r });
                }
                i = end;
            } else if (c === '*' || c === '_' || (c === '~' && text[i + 1] === '~')) {
                flush();
                const n = new RegExp('^\\' + c + '+').exec(rest)[0].length, before = i ? text[i - 1] : ' ', next = text[i + n] || ' ';
                const space = /\s/, left = !space.test(next) && (!PUNCT.test(next) || space.test(before) || PUNCT.test(before)), right = !space.test(before) && (!PUNCT.test(before) || space.test(next) || PUNCT.test(next));
                parts.push({ mark: c, n, open: left && (c !== '_' || !right || PUNCT.test(before)), close: right && (c !== '_' || !left || PUNCT.test(next)) });
                i += n;
            } else if (c === '\n') {
                if (/ {2,}$/.test(plain)) plain = plain.replace(/ +$/, '') + '\n';
                else plain = plain.replace(/ $/, '') + ' ';
                i++;
            } else if ((m = /^https?:\/\/[^\s<>]*[^\s<>.,:;"')\]!?]/i.exec(rest)) && !base.link && !/\w$/.test(plain)) {
                flush();
                parts.push({ run: { ...base, text: m[0], link: m[0] } });
                i += m[0].length;
            } else {
                plain += c;
                i++;
            }
        }
        flush();
        // Each closing mark takes the nearest opening one of its kind.
        for (let k = 0; k < parts.length; k++) {
            const close = parts[k];
            while (close.mark && close.close && close.n > 0) {
                let o = k - 1;
                while (o >= 0 && !(parts[o].mark === close.mark && parts[o].open && parts[o].n > 0 && !((parts[o].close || close.open) && (parts[o].n + close.n) % 3 === 0 && (parts[o].n % 3 || close.n % 3)))) o--;
                if (o < 0) break;
                const two = close.mark === '~' || (parts[o].n >= 2 && close.n >= 2), look = close.mark === '~' ? { strike: true } : two ? { bold: true } : { italic: true };
                for (let j = o + 1; j < k; j++) {
                    if (parts[j].run && parts[j].run.note === undefined && parts[j].run.image === undefined) parts[j].run = { ...parts[j].run, ...look };
                    else if (parts[j].mark && parts[j].n > 0) Object.assign(parts[j], { run: { ...base, ...look, text: parts[j].mark.repeat(parts[j].n) }, mark: undefined });
                }
                parts[o].n -= two ? 2 : 1;
                close.n -= two ? 2 : 1;
            }
        }
        const out = [];
        for (const p of parts) {
            const r = p.run || (p.n > 0 ? { ...base, text: p.mark.repeat(p.n) } : null), last = out[out.length - 1];
            if (!r) continue;
            if (last && last.text !== undefined && r.text !== undefined && office.doc.sameLook(last, r)) last.text += r.text;
            else out.push({ ...r });
        }
        return out;
    };

    // ---- blocks in ---------------------------------------------------------------------------

    const LIST = /^( {0,3})([-+*]|\d{1,9}[.)])( {1,4}(?=\S)| *$|(?= {5}))/;
    const RULE = /^ {0,3}([-*_])( *\1){2,} *$/;
    const FENCE = /^( {0,3})(`{3,}(?!.*`)|~{3,}) *([^\s`]*).*$/;
    const cellsOf = (line) => {
        const out = [''];
        const s = line.trim().replace(/^\|/, '').replace(/(^|[^\\])\|$/, '$1');
        for (let i = 0; i < s.length; i++) {
            if (s[i] === '\\' && s[i + 1] === '|') out[out.length - 1] += s[++i];
            else if (s[i] === '|') out.push('');
            else out[out.length - 1] += s[i];
        }
        return out.map((c) => c.trim());
    };
    const parse = (lines, refs) => {
        const out = [];
        let para = [];
        const flush = () => {
            if (para.length) out.push({ type: 'paragraph', runs: inline(para.join('\n').trim(), refs) });
            para = [];
        };
        for (let i = 0; i < lines.length; i++) {
            const line = lines[i];
            let m;
            if (!line.trim()) {
                flush();
            } else if ((m = FENCE.exec(line))) {
                flush();
                const code = [], end = new RegExp('^ {0,3}\\' + m[2][0] + '{' + m[2].length + ',} *$'), strip = new RegExp('^ {0,' + m[1].length + '}');
                for (i++; i < lines.length && !end.test(lines[i]); i++) code.push(lines[i].replace(strip, ''));
                out.push(m[3] === 'math' ? { type: 'paragraph', align: 'center', runs: [formula(code.join('\n'), true)] } : { type: 'code', text: code.join('\n') });
            } else if (/^ {0,3}\$\$/.test(line) && (/^ {0,3}\$\$(?:(?!\$\$).)+\$\$\s*$/.test(line) || (!/\$\$.*\$\$/.test(line) && lines.slice(i + 1).some((l) => /\$\$\s*$/.test(l))))) {
                flush();
                const latex = [line.replace(/^ *\$\$/, '')];
                while (!/\$\$\s*$/.test(latex[latex.length - 1])) latex.push(lines[++i]);
                out.push({ type: 'paragraph', align: 'center', runs: [formula(latex.join('\n').replace(/\$\$\s*$/, ''), true)] });
            } else if (!para.length && /^ {4}/.test(line)) {
                const code = [];
                for (; i < lines.length && (/^ {4}/.test(lines[i]) || !lines[i].trim()); i++) code.push(lines[i].slice(4));
                i--;
                out.push({ type: 'code', text: code.join('\n').replace(/\n+$/, '') });
            } else if ((m = /^ {0,3}(#{1,6})(?:\s+(.*?))?(?:\s+#+)?\s*$/.exec(line))) {
                flush();
                out.push({ type: 'heading', level: m[1].length, runs: inline(m[2] || '', refs) });
            } else if (para.length && (m = /^ {0,3}(=+|-+) *$/.exec(line))) {
                const runs = inline(para.join('\n').trim(), refs);
                para = [];
                out.push({ type: 'heading', level: m[1][0] === '=' ? 1 : 2, runs });
            } else if (RULE.test(line)) {
                flush();
                out.push({ type: 'rule' });
            } else if (/^ {0,3}>/.test(line)) {
                flush();
                const inside = [];
                for (; i < lines.length && lines[i].trim() && (/^ {0,3}>/.test(lines[i]) || !(FENCE.test(lines[i]) || LIST.test(lines[i]) || RULE.test(lines[i]) || /^ {0,3}#{1,6}\s/.test(lines[i]))); i++) inside.push(lines[i].replace(/^ {0,3}> ?/, ''));
                i--;
                out.push({ type: 'quote', blocks: parse(inside, refs) });
            } else if ((m = LIST.exec(line)) && !(para.length && (!line.slice(m[0].length).trim() || (/^\d/.test(m[2]) && parseInt(m[2], 10) !== 1)))) {
                flush();
                const ordered = /\d/.test(m[2]), kind = m[2].slice(-1), list = { type: 'list', ordered, items: [] };
                if (ordered && parseInt(m[2], 10) !== 1) list.start = parseInt(m[2], 10);
                while (i < lines.length && (m = LIST.exec(lines[i])) && m[2].slice(-1) === kind && !RULE.test(lines[i])) {
                    const width = m[1].length + m[2].length + (m[3].length || 1), item = [lines[i].slice(m[0].length)];
                    for (i++; i < lines.length; i++) {
                        const l = lines[i], indent = /^ */.exec(l)[0].length;
                        if (!l.trim()) {
                            const next = lines.slice(i + 1).find((x) => x.trim());
                            if (next === undefined || /^ */.exec(next)[0].length < width) break;
                            item.push('');
                        } else if (indent >= width) {
                            item.push(l.slice(width));
                        } else if (item[item.length - 1].trim() && !LIST.test(l) && !FENCE.test(l) && !RULE.test(l) && !/^ {0,3}(#{1,6}\s|>)/.test(l)) {
                            item.push(l.trim());  // a paragraph that goes on
                        } else {
                            break;
                        }
                    }
                    const blocks = parse(item, refs), first = blocks[0] && blocks[0].type === 'paragraph' && blocks[0].runs[0], box = first && first.text && /^\[([ xX])\]\s+/.exec(first.text);
                    if (box) {
                        const check = box[1] !== ' ';
                        first.text = ' ' + first.text.slice(box[0].length);
                        blocks[0].runs.unshift({ check, text: office.doc.signOf({ check }) });
                    }
                    list.items.push({ blocks });
                    while (i < lines.length && !lines[i].trim() && LIST.test(lines.slice(i).find((x) => x.trim()) || '')) i++;
                }
                i--;
                out.push(list);
            } else if (line.includes('|') && i + 1 < lines.length && /^ {0,3}\|?( *:?-+:? *\|)* *:?-+:? *\|? *$/.test(lines[i + 1]) && lines[i + 1].includes('-') && cellsOf(line).length === cellsOf(lines[i + 1]).length) {
                flush();
                const align = cellsOf(lines[i + 1]).map((c) => /^:.*:$/.test(c) ? 'center' : /:$/.test(c) ? 'right' : undefined);
                const row = (l) => {
                    const cells = cellsOf(l);
                    return align.map((a, k) => {
                        const cell = { blocks: [{ type: 'paragraph', runs: inline(cells[k] || '', refs) }] };
                        if (a) cell.align = a;
                        return cell;
                    });
                };
                const rows = [{ header: true, cells: row(line) }];
                for (i += 2; i < lines.length && lines[i].trim() && !/^ {0,3}(>|#{1,6}\s|`{3})/.test(lines[i]); i++) rows.push({ cells: row(lines[i]) });
                i--;
                out.push({ type: 'table', rows });
            } else if (!para.length && /^ {0,3}<(?:!--|\/?(?:address|article|aside|blockquote|center|details|div|dl|figure|footer|form|h[1-6]|header|hr|main|nav|ol|p|pre|section|summary|table|ul|img)\b)/i.test(line)) {
                const html = [];
                for (; i < lines.length && lines[i].trim(); i++) html.push(lines[i]);
                out.push(...doc.fromHTML(html.join('\n'), { base: refs.base }));
            } else {
                para.push(line.replace(/^ +/, ''));
            }
        }
        flush();
        return out;
    };
    const fromMarkdown = (text, options = {}) => {
        const refs = { links: new Map(), notes: new Map(), base: options.base }, lines = [];
        let fence = null;
        const source = String(text).replace(/^\ufeff/, '').replace(/\r\n?/g, '\n').split('\n').map((l) => l.replace(/\t/g, (m, at) => ' '.repeat(4 - at % 4)));
        for (let i = 0; i < source.length; i++) {
            const line = source[i], f = FENCE.exec(line);
            if (fence ? new RegExp('^ {0,3}\\' + fence[0] + '{' + fence.length + ',} *$').test(line) : f) fence = fence ? null : f[2];
            let m = fence ? null : /^ {0,3}\[\^([^\]\s]+)\]:\s*(.*)$/.exec(line);
            if (m) {
                const note = [m[2]];
                while (i + 1 < source.length && /^ {2,}\S/.test(source[i + 1])) note.push(source[++i].trim());
                refs.notes.set(m[1].toLowerCase(), note.join(' '));
                continue;
            }
            m = fence ? null : /^ {0,3}\[([^\]]+)\]:\s*(?:<([^<>]*)>|(\S+))(?:\s+(?:"[^"]*"|'[^']*'|\([^()]*\)))?\s*$/.exec(line);
            if (m) refs.links.set(m[1].trim().toLowerCase().replace(/\s+/g, ' '), unescape(m[2] !== undefined ? m[2] : m[3]));
            else lines.push(line);
        }
        return parse(lines, refs);
    };

    // ---- Markdown out ------------------------------------------------------------------------

    const guard = (s) => {
        const t = s.replace(/([\\`*_[\]<])/g, '\\$1').replace(/&(?=#?\w+;)/g, '\\&').replace(/~~/g, '\\~~');
        return /\$[^]*\$/.test(s) ? t.replace(/\$/g, () => '\\$') : t;  // two could be around a formula
    };
    const toMarkdown = (content, options = {}) => {
        const notes = [];
        // `flat`: on one line, for a cell or a heading.
        const spans = (list, flat) => runsOf(list).map((r) => {
            if (r.note !== undefined) return '[^' + notes.push(r.note) + ']';
            if (r.math !== undefined || r.latex !== undefined) {
                const { tree, display } = office.math.formula(r), latex = office.math.toLatex(tree).replace(/\s*\n\s*/g, ' ');
                return display && !flat ? '$$' + latex + '$$' : '$' + latex + '$';
            }
            if (office.doc.isCheck(r)) return r.check ? '[x]' : '[ ]';
            if (r.image !== undefined) {
                const src = typeof r.image === 'string' ? r.image : options.images ? options.images(r.image, notes.pictures = (notes.pictures || 0) + 1) : 'data:image/' + (office.imageInfo(r.image) || { type: 'png' }).type + ';base64,' + globalThis.btoa(office.latin(office.bytesView(r.image)));
                const image = '![' + guard(r.alt || '') + '](' + (/[\s()]/.test(src) ? '<' + src + '>' : src) + ')';
                return r.link ? '[' + image + '](' + r.link + ')' : image;
            }
            const raw = r.field ? { page: '1', pages: '1', date: new Date().toISOString().slice(0, 10) }[r.field] || '' : String(r.text === undefined ? '' : r.text), m = /^(\s*)([^]*?)(\s*)$/.exec(raw);
            const line = (t) => t.replace(/\r?\n/g, flat ? '<br>' : '\\\n');
            if (!m[2]) return line(raw);
            let s;
            if (r.code) {
                const n = '`'.repeat(Math.max(0, ...(m[2].match(/`+/g) || []).map((x) => x.length)) + 1);
                s = n + (n.length > 1 ? ' ' + m[2] + ' ' : m[2]) + n;
            } else {
                s = r.link === m[2] ? m[2] : line(guard(m[2]));
            }
            if (r.script) s = r.script === 'sub' ? '<sub>' + s + '</sub>' : '<sup>' + s + '</sup>';
            if (r.strike) s = '~~' + s + '~~';
            if (r.italic) s = '*' + s + '*';
            if (r.bold) s = '**' + s + '**';
            if (r.link) s = r.link === m[2] && /^https?:/.test(r.link) ? '<' + r.link + '>' : '[' + s + '](' + (/[\s()]/.test(r.link) ? '<' + r.link + '>' : r.link) + ')';
            return line(m[1]) + s + line(m[3]);
        }).join('').replace(/\*\*\*\*(?=\S)/g, '');
        // What would read as something else at a line's start.
        const start = (s) => s.replace(/^(\s*)([-+](?=\s|$)|#{1,6}(?=\s|$)|>|=+\s*$)/gm, '$1\\$2').replace(/^(\s*\d{1,9})([.)])(?=\s|$)/gm, '$1\\$2');
        const list = (blocks) => blocks.map(one).filter((s) => s !== '');
        const indent = (s, by) => s.replace(/\n(?!\n|$)/g, '\n' + ' '.repeat(by));
        const one = (b) => {
            const runs = b.runs !== undefined ? b.runs : b.text;
            switch (b.type) {
                case 'heading': return '#'.repeat(Math.min(6, Math.max(1, b.level || 1))) + ' ' + spans(runs, true);
                case 'list': {
                    const items = (b.items || []).map((i, n) => {
                        const mark = b.ordered ? (b.start === undefined ? 1 : b.start) + n + '. ' : '- ', blocks = i && typeof i === 'object' && !Array.isArray(i) && !i.type && i.blocks ? blocksOf(i.blocks) : blocksOf(i);
                        const parts = blocks.map(one), tight = blocks.every((x, k) => k === 0 || x.type === 'list');
                        return { tight, text: mark + indent(parts.join(tight ? '\n' : '\n\n'), mark.length) };
                    });
                    return items.map((i) => i.text).join(items.every((i) => i.tight) ? '\n' : '\n\n');
                }
                case 'table': {
                    const rows = (b.rows || []).map((r) => Array.isArray(r) ? { cells: r } : r);
                    if (b.header) rows.unshift({ header: true, cells: b.header });
                    const cell = (c) => {
                        const o = c && typeof c === 'object' && !Array.isArray(c) && !c.type ? (c.blocks ? c.blocks : c.runs !== undefined ? c.runs : c.text) : c;
                        return blocksOf(o).map((x) => x.type === 'paragraph' || x.type === 'heading' ? spans(x.runs !== undefined ? x.runs : x.text, true) : doc.toText([x]).replace(/\n/g, '<br>')).join('<br>').replace(/\|/g, '\\|');
                    };
                    const grid = rows.map((r) => (r.cells || []).flatMap((c) => [cell(c), ...new Array(Math.max(0, (c && c.colspan || 1) - 1)).fill('')]));
                    const wide = Math.max(1, ...grid.map((r) => r.length)), line = (r) => '| ' + Array.from({ length: wide }, (_, k) => r[k] || '').join(' | ') + ' |';
                    if (!rows.length || !rows[0].header) grid.unshift([]);
                    const like = rows.length ? rows[rows.length - 1].cells || [] : [];
                    const dashes = Array.from({ length: wide }, (_, k) => ({ right: '---:', center: ':---:' })[like[k] && like[k].align] || '---');
                    return [...(b.caption ? [guard(b.caption), ''] : []), line(grid[0]), '| ' + dashes.join(' | ') + ' |', ...grid.slice(1).map(line)].join('\n');
                }
                case 'quote': return list(blocksOf(b.blocks || b.runs || b.text)).join('\n\n').split('\n').map((l) => l ? '> ' + l : '>').join('\n');
                case 'code': {
                    const fence = '`'.repeat(Math.max(3, ...((b.text || '').match(/`{3,}/g) || []).map((x) => x.length + 1)));
                    return fence + '\n' + (b.text || '') + '\n' + fence;
                }
                case 'rule': case 'pageBreak': return '---';
                case 'toc': return '';
                case 'image': return spans([{ ...b, type: undefined, image: b.image !== undefined ? b.image : b.data }]);
                default: return start(spans(runs));
            }
        };
        const body = list(office.doc.settle(content && content.blocks ? content.blocks : blocksOf(content), ['math', 'check'], options.numbering || (content && content.blocks && !content.type ? content.numbering : undefined))).join('\n\n').replace(/^---$(?=\n)/, '***');
        let out = body;
        for (let i = 0; i < notes.length; i++) out += (i ? '\n' : '\n\n') + '[^' + (i + 1) + ']: ' + spans(notes[i], true);
        return out + '\n';
    };

    // ---- PDF ------------------------------------------------------------------------------------

    const SIZES = { a3: [841.9, 1190.55], a4: [595.3, 841.9], a5: [419.55, 595.3], letter: [612, 792], legal: [612, 1008] };
    // A document's page in points, as { w, h, top, right, bottom, left }.
    const pageOf = (page = {}) => {
        const size = Array.isArray(page.size) ? page.size.map((v) => points(v, 'pt')) : SIZES[String(page.size || 'a4').toLowerCase()];
        if (!size || !(size[0] > 0 && size[1] > 0)) throw new TypeError("doc: a page's size is A3, A4, A5, Letter, Legal or [width, height]");
        const flip = page.landscape && size[0] < size[1], side = (k) => {
            const v = page.margin && typeof page.margin === 'object' ? page.margin[k] : page.margin, n = v === undefined ? 72 : points(v, 'pt');
            if (n === undefined) throw new TypeError("doc: the margin '" + v + "' is not a length");
            return n;
        };
        return { w: size[flip ? 1 : 0], h: size[flip ? 0 : 1], top: side('top'), right: side('right'), bottom: side('bottom'), left: side('left') };
    };
    office.pageOf = pageOf;
    // A header or footer as the content of one of the page's margin boxes.
    const marginBox = (name, content) => {
        const blocks = typeof content === 'string' ? (/<[a-z][^>]*>/i.test(content) ? doc.fromHTML(content) : blocksOf(content)) : blocksOf(content);
        const parts = [];
        const add = (t) => String(t).split(/(\{pages?\})/).forEach((x) => { if (x) parts.push(x === '{page}' ? 'counter(page)' : x === '{pages}' ? 'counter(pages)' : '"' + x.replace(/["\\]/g, '\\$&').replace(/\r?\n/g, '\\a ') + '"'); });
        blocks.forEach((b, i) => {
            if (i) parts.push('"\\a "');
            for (const r of runsOf(b.runs !== undefined ? b.runs : b.text)) {
                if (r.field === 'page') parts.push('counter(page)');
                else if (r.field === 'pages') parts.push('counter(pages)');
                else if (r.field === 'date') add(new Date().toLocaleDateString());
                else if (r.text) add(r.text);
            }
        });
        const align = (blocks[0] && blocks[0].align) || 'left', side = align === 'right' ? 'right' : align === 'center' ? 'center' : 'left';
        return parts.length ? '@' + name + '-' + side + '{content:' + parts.join(' ') + ';white-space:pre;font:10pt Calibri,Carlito,sans-serif;text-align:' + side + '}' : '';
    };
    const lookCss = (s) => {
        const p = [], add = (k, v) => { if (v !== undefined) p.push(k + ':' + v); };
        add('font-family', s.font && "'" + s.font.replace(/['\\;]/g, '') + "',Carlito,sans-serif");
        add('font-size', s.size && s.size + 'pt');
        add('color', s.color);
        add('background', s.fill || s.background);
        add('font-weight', s.bold === undefined ? undefined : s.bold ? 'bold' : 'normal');
        add('font-style', s.italic === undefined ? undefined : s.italic ? 'italic' : 'normal');
        add('text-align', s.align);
        add('line-height', s.line && String(Math.round(s.line * 122) / 100));  // of the font's own line, not its size
        add('margin-top', s.before === undefined ? undefined : s.before + 'pt');
        add('margin-bottom', s.after === undefined ? undefined : s.after + 'pt');
        add('margin-left', s.indent === undefined ? undefined : s.indent + 'pt');
        return p.join(';');
    };
    const pdfPage = (content, options) => {
        const read = content && typeof content === 'object' && content.blocks && !content.type ? content : null, o = { ...(read || {}), ...options };
        const styles = {}, key = office.doc.styleKey;
        for (const set of [office.doc.STYLES, read ? read.styles : {}, options.styles || {}]) for (const name in set || {}) styles[key(name)] = { ...styles[key(name)], ...set[name] };
        const page = pageOf(o.page);
        const css = ['@page{size:' + page.w + 'pt ' + page.h + 'pt;margin:' + ['top', 'right', 'bottom', 'left'].map((side) => page[side] + 'pt').join(' ') + ';'+ (o.header !== undefined ? marginBox('top', o.header) : '') + (o.footer !== undefined ? marginBox('bottom', o.footer) : '') + '}'];
        if (o.firstHeader !== undefined || o.firstFooter !== undefined) {
            const none = (name) => ['left', 'center', 'right'].map((s) => '@' + name + '-' + s + '{content:none}').join('');
            css.push('@page:first{' + none('top') + none('bottom') + marginBox('top', o.firstHeader === undefined ? '' : o.firstHeader) + marginBox('bottom', o.firstFooter === undefined ? '' : o.firstFooter) + '}');
        }
        const rule = (selector, name) => { if (styles[key(name)]) css.push('.bro-doc ' + selector + '{' + lookCss(styles[key(name)]) + '}'); };
        css.push('.bro-doc{' + lookCss(styles.normal) + ';margin:0;color:' + (styles.normal.color || '#000') + '}.bro-doc *{box-sizing:border-box}.bro-doc p,.bro-doc li{orphans:2;widows:2;margin:0 0 ' + (styles.normal.after === undefined ? 8 : styles.normal.after) + 'pt}');
        for (let i = 1; i <= 6; i++) rule('h' + i, 'heading ' + i);
        css.push('.bro-doc h1,.bro-doc h2,.bro-doc h3,.bro-doc h4,.bro-doc h5,.bro-doc h6{break-after:avoid;font-weight:normal}');
        rule('blockquote', 'Quote');
        rule('pre', 'Code Block');
        rule('code', 'Code');
        rule('caption', 'caption');
        css.push('.bro-doc pre{white-space:pre-wrap;padding:4pt}.bro-doc pre code{font:inherit}.bro-doc table{border-collapse:collapse;margin:0 0 8pt}.bro-doc td,.bro-doc th{border:0.5pt solid #a6a6a6;padding:2pt 5.4pt;text-align:left;vertical-align:top}'
            + '.bro-doc th{font-weight:bold}.bro-doc td p,.bro-doc th p{margin:0}.bro-doc tr{break-inside:avoid}.bro-doc img{max-width:100%}.bro-doc a{color:#0563c1}.bro-doc ul,.bro-doc ol{margin:0 0 8pt;padding-left:36pt}.bro-doc li{margin:0 0 3pt}'
            + '.bro-doc hr{border:0;border-top:0.75pt solid #a6a6a6}.bro-doc table[style*="none"] td,.bro-doc table[style*="none"] th{border:0}.bro-doc .bro-note{float:footnote;font-size:10pt}'
            + ".bro-doc .bro-toc p{margin:0 0 5pt}.bro-doc .bro-toc a{color:inherit;text-decoration:none}.bro-doc .bro-toc a::after{content:leader('.') target-counter(attr(href),page)}.bro-doc .bro-break{break-after:page}");
        for (const name in styles) css.push('.bro-doc [data-style="' + name.replace(/["\\]/g, '') + '"]{' + lookCss(styles[name]) + '}');
        // A note is a sign in the text until the HTML is made, and an element that
        // goes to the foot of its page after; a table of contents links to its headings.
        const notes = [], heads = [], noteOf = /\ue000(\d+)\ue001/g;
        const mark = (v) => {
            if (Array.isArray(v)) return v.map(mark);
            if (!v || typeof v !== 'object' || ArrayBuffer.isView(v) || v instanceof ArrayBuffer) return v;
            if (v.note !== undefined) return { text: '\ue000' + notes.push(v.note) + '\ue001' };
            const out = { ...v };
            for (const k of ['runs', 'items', 'rows', 'cells', 'blocks', 'header']) if (out[k] !== undefined && typeof out[k] === 'object') out[k] = mark(out[k]);
            if (out.type === 'heading') {
                out.id = out.id || 'bro-h' + heads.length;
                heads.push(out);
            }
            if (out.style) out.style = key(out.style);
            return out;
        };
        const blocks = mark(office.doc.settle(read ? read.blocks : typeof content === 'string' ? (/<[a-z][^>]*>/i.test(content) ? doc.fromHTML(content, { base: options.base }) : blocksOf(content)) : blocksOf(content), ['math', 'check', 'section', 'textbox'], o.numbering));
        const body = office.doc.sectioned(blocks, read ? read.columns : undefined, (b) => {
            if (b.type === 'pageBreak') return '<div class="bro-break"></div>';
            if (b.type !== 'toc') return doc.toHTML([b]);
            const lines = heads.filter((h) => (h.level || 1) <= (b.levels || 3));
            return '<div class="bro-toc">' + (b.title ? '<p><b>' + office.esc(b.title) + '</b></p>' : '') + lines.map((h) => '<p style="margin-left:' + ((h.level || 1) - 1) * 11 + 'pt"><a href="#' + office.esc(h.id) + '">' + office.esc(runsOf(h.runs !== undefined ? h.runs : h.text).map((r) => r.text || '').join('').replace(noteOf, '')) + '</a></p>').join('') + '</div>';
        }).replace(noteOf, (m, n) => '<span class="bro-note">' + doc.toHTML([{ type: 'paragraph', runs: runsOf(notes[n - 1]).filter((r) => r.note === undefined) }]).replace(/^<p>|<\/p>$/g, '') + '</span>');
        return { css: css.join('\n'), body, width: page.w - page.left - page.right, properties: o.properties || {} };
    };
    // Lays a document out as pages, by bro.pdf.print. It is in the page only during
    // the call.
    const toPDF = (content, options = {}) => {
        const document = globalThis.document;
        if (!document || !document.body) throw new Error('bro.doc: a PDF is made in a page, not in a Worker');
        const { css, body, width, properties } = pdfPage(content, options), style = document.createElement('style'), root = document.createElement('div');
        style.textContent = css;
        root.className = 'bro-doc';
        root.style.cssText = 'display:block;flex:none;width:' + width + 'pt';
        root.innerHTML = body;
        document.head.appendChild(style);
        document.body.appendChild(root);
        try {
            return globalThis.bro.pdf.print(root, { title: properties.title, author: properties.creator, subject: properties.subject, keywords: properties.keywords });
        } finally {
            root.remove();
            style.remove();
        }
    };

    // ---- as formats ------------------------------------------------------------------------------

    // What `read` answers for a format that is only blocks.
    office.documentOf = (blocks, more = {}) => {
        const d = { blocks, properties: {}, page: {}, styles: {}, ...more };
        return Object.defineProperties(d, { html: { value: (options) => doc.toHTML(d, options) }, text: { value: () => doc.toText(d) } });
    };
    const text = (probe) => office.textOfBytes(probe.bytes).replace(/^\ufeff/, '');
    office.addFormat('doc', {
        ext: ['html', 'htm', 'xhtml'], is: (p) => /^(html?|xhtml)$/.test(p.ext) || /^\s*(<\?xml[^>]*>\s*)?(<!--[^]*?-->\s*)*<(!doctype\s+html|html)\b/i.test(p.start),
        read(p, options) {
            const html = text(p), title = /<title[^>]*>([^<]*)<\/title>/i.exec(html);
            return office.documentOf(doc.fromHTML(html, options), { properties: title && title[1].trim() ? { title: entities(title[1].trim()) } : {} });
        },
        write: (content, options) => encode(doc.toHTML(contentOf(content, options), { page: true })),
    });
    const contentOf = (content, options) => {
        const { properties, numbering, language } = options, more = { properties, ...(numbering ? { numbering } : {}), ...(language ? { language } : {}) };
        if (content && content.blocks && !content.type) return numbering || language ? { ...content, ...more, properties: properties || content.properties } : content;
        return { ...more, blocks: typeof content === 'string' && /<[a-z][^>]*>/i.test(content) ? doc.fromHTML(content, options) : blocksOf(content) };
    };
    office.contentOf = contentOf;
    // The same with its blocks made plain but for what the format has too (office_doc_more.js).
    office.settled = (content, options, keep) => {
        const c = contentOf(content, options);
        return { ...c, blocks: office.doc.settle(blocksOf(c.blocks), keep, c.numbering) };
    };
    office.addFormat('doc', { ext: ['md', 'markdown'], is: (p) => p.ext === 'md' || p.ext === 'markdown', read: (p, options) => office.documentOf(fromMarkdown(text(p), options)), write: (content, options) => encode(toMarkdown(contentOf(content, options), options)) });
    office.addFormat('doc', { ext: ['txt'], is: (p) => p.ext === 'txt', read: (p) => office.documentOf(blocksOf(text(p).replace(/\r\n?/g, '\n'))), write: (content, options) => encode(doc.toText(contentOf(content, options)) + '\n') });
    office.addFormat('doc', { ext: ['pdf'], write: toPDF });
    Object.assign(doc, { fromMarkdown, toMarkdown, toPDF: (content, options) => toPDF(content, options) });
})();
