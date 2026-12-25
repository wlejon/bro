// bro.doc (docs/doc-api.js): documents as a list of blocks, from and to docx and
// HTML. office_doc_read.js reads docx; this file has the blocks, HTML and the
// writer. Lengths are points, but a picture's are CSS pixels.

(function () {
    const office = globalThis.__bro_office;
    const { HEAD, esc, el, textEl, xmlns, kids, kid, textOf, points, emu, color, needColor, tied, sig, Package } = office;

    // ---- blocks ----------------------------------------------------------------------

    const runsOf = (x) => {
        if (x === undefined || x === null) return [];
        if (Array.isArray(x)) return x.flatMap(runsOf);
        return typeof x === 'object' ? [x] : [{ text: String(x) }];
    };
    const paragraph = (x) => ({ type: 'paragraph', runs: runsOf(x) });
    // What an item, a cell or a header is given as: text, runs, a block, or blocks.
    const blocksOf = (x) => {
        if (x === undefined || x === null) return [];
        if (Array.isArray(x)) return x.some((b) => b && typeof b === 'object' && b.type) ? x.flatMap(blocksOf) : [paragraph(x)];
        if (typeof x !== 'object') return String(x).split('\n').map(paragraph);
        if (x.type) return [x];
        if (x.blocks) return blocksOf(x.blocks);
        return [paragraph(x.runs !== undefined ? x.runs : x)];
    };
    const contentOf = (x, base) => typeof x === 'string' && /<[a-z][^>]*>/i.test(x) ? fromHTML(x, { base }) : blocksOf(x);
    // An item given with `check` has the box to tick in front of its text.
    const listItem = (i) => {
        const own = i && typeof i === 'object' && !Array.isArray(i) && !i.type, blocks = own && i.blocks ? blocksOf(i.blocks) : blocksOf(i);
        if (!own || typeof i.check !== 'boolean' || (i.blocks === undefined && i.runs === undefined && /^[\u2610-\u2612]?$/.test(i.text || ''))) return blocks;
        const [first, ...rest] = blocks, para = first && first.type === 'paragraph' ? first : null;
        const { check, ...one } = i.blocks || i.runs !== undefined || !para ? {} : para.runs[0], runs = !para ? [] : i.blocks || i.runs !== undefined ? runsOf(para.runs !== undefined ? para.runs : para.text) : [one];
        return [{ ...(para || { type: 'paragraph' }), text: undefined, runs: [{ check: i.check, text: office.doc.signOf(i) }, { text: ' ' }, ...runs] }, ...(para ? rest : blocks)];
    };
    const tableRows = (t) => {
        const rows = (t.rows || []).map((r) => Array.isArray(r) ? { cells: r } : r);
        return t.header ? [{ header: true, cells: t.header }, ...rows] : rows;
    };
    const cellBlocks = (c) => c && typeof c === 'object' && !Array.isArray(c) && !c.type ? (c.blocks ? blocksOf(c.blocks) : blocksOf(c.runs !== undefined ? c.runs : c.text)) : blocksOf(c);

    // ---- HTML in ------------------------------------------------------------------------

    const SKIP = new Set(['script', 'style', 'head', 'template', 'noscript', 'title', 'meta', 'link', 'svg', 'iframe', 'video', 'audio', 'canvas', 'object', 'select', 'button', 'input', 'textarea']);
    const BLOCK = new Set(['html', 'body', 'p', 'div', 'section', 'article', 'main', 'header', 'footer', 'nav', 'aside', 'figure', 'figcaption', 'address', 'center', 'dl', 'dt', 'dd', 'form', 'fieldset', 'details', 'summary']);

    const cssOf = (node) => {
        const out = {};
        for (const d of (node.attrs.style || '').split(/;(?![^(]*\))/)) {
            const i = d.indexOf(':');
            if (i > 0) out[d.slice(0, i).trim().toLowerCase()] = d.slice(i + 1).replace(/!important/i, '').trim();
        }
        return out;
    };
    const inlineProps = (name, css, node, from) => {
        const p = { ...from };
        if ((name === 'ins' || name === 'del') && node.attrs['data-author'] !== undefined) {  // a tracked change
            const date = node.attrs.datetime ? new Date(node.attrs.datetime) : null;
            p.changes = [...(from.changes || []), { kind: name === 'ins' ? 'insert' : 'delete', author: node.attrs['data-author'], ...(date && !Number.isNaN(date.getTime()) ? { date } : {}) }];
            return p;
        }
        switch (name) {
            case 'b': case 'strong': case 'dt': p.bold = true; break;
            case 'i': case 'em': case 'cite': case 'var': case 'dfn': p.italic = true; break;
            case 'u': case 'ins': p.underline = true; break;
            case 's': case 'strike': case 'del': p.strike = true; break;
            case 'code': case 'kbd': case 'samp': case 'tt': p.code = true; break;
            case 'sub': p.script = 'sub'; break;
            case 'sup': p.script = 'super'; break;
            case 'mark': p.background = '#FFFF00'; break;
            case 'small': p.size = 9; break;
            case 'a': if (node.attrs.href) p.link = node.attrs.href; break;
            case 'font': if (node.attrs.color && color(node.attrs.color)) p.color = '#' + color(node.attrs.color); break;
        }
        const w = css['font-weight'];
        if (w) p.bold = w === 'bold' || w === 'bolder' || Number(w) >= 600;
        if (css['font-style']) p.italic = css['font-style'] !== 'normal';
        const deco = css['text-decoration'] || css['text-decoration-line'];
        if (deco) {
            if (/underline/.test(deco)) p.underline = true;
            if (/line-through/.test(deco)) p.strike = true;
            if (/none/.test(deco)) p.underline = false;
        }
        const c = css.color && color(css.color);
        if (c) p.color = '#' + c;
        const back = (css['background-color'] || css.background) && !BLOCK.has(name) && !/^(td|th|tr|table)$/.test(name) && color(css['background-color'] || css.background);
        if (back) p.background = '#' + back;
        const size = css['font-size'] && points(css['font-size']);
        if (size) p.size = size;
        if (css['font-family']) p.font = css['font-family'].split(',')[0].trim().replace(/^["']|["']$/g, '');
        if (css['vertical-align'] === 'super' || css['vertical-align'] === 'sub') p.script = css['vertical-align'];
        if (/^pre/.test(css['white-space'] || '') || name === 'pre') p.pre = true;
        for (const k in p) if (p[k] === false && !from[k]) delete p[k];
        return p;
    };
    const blockProps = (name, css, node, from) => {
        const p = { ...from };
        delete p.id;
        const align = css['text-align'] || node.attrs.align || (name === 'center' ? 'center' : '');
        if (/^(left|center|right|justify)$/.test(align)) p.align = align;
        const length = (key, prop) => {
            const v = css[key] && points(css[key]);
            if (v !== undefined && v !== '') p[prop] = v;
        };
        length('margin-left', 'indent');
        length('text-indent', 'firstIndent');
        length('margin-top', 'before');
        length('margin-bottom', 'after');
        if (/^\d*\.?\d+$/.test(css['line-height'] || '')) p.line = Number(css['line-height']);
        const back = (css['background-color'] || css.background) && color(css['background-color'] || css.background);
        if (back) p.fill = '#' + back;
        if (node.attrs['data-style']) p.style = node.attrs['data-style'];
        if (node.attrs.id) p.id = node.attrs.id;
        return p;
    };
    // White space as HTML shows it.
    const collapse = (runs) => {
        const out = [];
        let space = true;
        for (const r of runs) {
            const { pre, ...run } = r;
            if (run.text !== undefined && !pre) {
                run.text = run.text.replace(/[ \t\r\n\f]+/g, ' ');
                if (space) run.text = run.text.replace(/^ /, '');
                if (!run.text) continue;
            }
            space = run.text !== undefined && /[ \n]$/.test(run.text);
            const last = out[out.length - 1];
            if (last && last.text !== undefined && run.text !== undefined && sameLook(last, run)) last.text += run.text;
            else out.push(run);
        }
        const last = out[out.length - 1];
        if (last && last.text !== undefined && !(runs.length && runs[runs.length - 1].pre)) {
            last.text = last.text.replace(/ $/, '');
            if (!last.text) out.pop();
        }
        return out;
    };
    const sameLook = (a, b) => {
        const key = (r) => JSON.stringify(Object.keys(r).filter((k) => k !== 'text').sort().map((k) => [k, r[k]]));
        // Of these, one does not go on in the next.
        const alone = (r) => ['math', 'latex', 'check', 'instr', 'ref'].some((k) => r[k] !== undefined);
        return !alone(a) && !alone(b) && key(a) === key(b);
    };

    const htmlTable = (node, props, options) => {
        const table = { type: 'table', rows: [] }, css = cssOf(node);
        const spans = [];
        const row = (tr, head) => {
            const cells = kids(tr).filter((c) => c.name === 'td' || c.name === 'th').map((c) => {
                const s = cssOf(c), out = {}, para = blockProps(c.name, s, c, {});
                const fill = para.fill || (color(c.attrs.bgcolor || '') && '#' + color(c.attrs.bgcolor));
                delete para.fill;
                delete para.id;
                out.blocks = htmlBlocks(c, inlineProps(c.name, s, c, props), para, options);
                if (Number(c.attrs.colspan) > 1) out.colspan = Math.min(63, Math.floor(Number(c.attrs.colspan)));
                if (Number(c.attrs.rowspan) > 1) out.rowspan = Math.floor(Number(c.attrs.rowspan));
                if (fill) out.fill = fill;
                if (c.name === 'th') out.header = true;
                const v = s['vertical-align'] || c.attrs.valign;
                if (/^(top|middle|bottom)$/.test(v || '')) out.valign = v;
                return out;
            });
            if (cells.length) table.rows.push(head || cells.every((c) => c.header) && !table.rows.length ? { header: true, cells } : { cells });
        };
        const walk = (n, head) => {
            for (const c of kids(n)) {
                if (c.name === 'tr') row(c, head);
                else if (c.name === 'thead' || c.name === 'tbody' || c.name === 'tfoot') walk(c, c.name === 'thead');
                else if (c.name === 'colgroup') walk(c, false);
                else if (c.name === 'col') spans.push(points(cssOf(c).width || c.attrs.width || ''));
                else if (c.name === 'caption') table.caption = textOf(c).trim();
            }
        };
        walk(node, false);
        if (spans.length && spans.every((w) => w > 0)) table.widths = spans;
        if (/^(none|0)/.test(css.border || '') || node.attrs.border === '0') table.border = false;
        return table;
    };
    const imageRun = (node, css, options) => {
        const src = node.attrs.src || '';
        if (!src) return null;
        const run = { image: src };
        if (!/^data:/i.test(src)) {
            const file = decodeURIComponent(src.replace(/^file:\/\/(?=\/)/i, '').replace(/^\/(?=[A-Za-z]:)/, ''));
            run.image = options.base && !/^([A-Za-z]:)?[\\/]/.test(file) ? options.base.replace(/[\\/]$/, '') + '/' + file : file;
        }
        const px = (v) => {
            const p = v && points(v);
            return p > 0 ? p / 0.75 : undefined;
        };
        const width = px(css.width) || px(node.attrs.width), height = px(css.height) || px(node.attrs.height);
        if (width) run.width = width;
        if (height) run.height = height;
        if (node.attrs.alt) run.alt = node.attrs.alt;
        return run;
    };
    const htmlBlocks = (root, props, para, options) => {
        const out = [];
        let runs = [];
        const flush = (p) => {
            const list = collapse(runs);
            runs = [];
            if (list.length) out.push({ type: 'paragraph', ...p, runs: list });
        };
        const walk = (node, props, p) => {
            for (const c of node.children) {
                if (typeof c === 'string') {
                    runs.push({ ...props, text: c });
                    continue;
                }
                const css = cssOf(c), name = c.name;
                if (name === 'input' && (c.attrs.type || '').toLowerCase() === 'checkbox') {
                    const check = c.attrs.checked !== undefined;
                    runs.push({ ...props, check, text: office.doc.signOf({ check }), pre: true });
                    continue;
                }
                if (name === 'math') {
                    const tree = office.math.treeOf(c), display = tree.attrs.display === 'block';
                    runs.push({ ...props, math: office.math.toMathML(tree, display), text: office.math.plain({ math: c }), pre: true, ...(display ? { display } : {}) });
                    continue;
                }
                const columns = Number(css['column-count'] || c.attrs['data-columns']);
                if (BLOCK.has(name) && columns > 1 && columns <= 45) {
                    const gap = points(css['column-gap'] || '');
                    flush(p);
                    out.push({ type: 'section', start: 'continuous', columns: { count: Math.floor(columns), ...(gap >= 0 ? { gap } : {}), ...(css['column-rule'] ? { line: true } : {}) } });
                    walk(c, inlineProps(name, css, c, props), p);
                    flush(p);
                    out.push({ type: 'section', start: 'continuous', columns: 1 });
                    continue;
                }
                if (c.attrs['data-box'] !== undefined) {
                    const float = c.attrs['data-box'], width = points(css.width || ''), height = points(css['min-height'] || css.height || ''), fill = color(css['background-color'] || '');
                    flush(p);
                    out.push({ type: 'textbox', blocks: htmlBlocks(c, props, {}, options), ...(width > 0 ? { width } : {}), ...(height > 0 ? { height } : {}), ...(/^(left|right|center)$/.test(float) ? { float } : {}), ...(fill ? { fill: '#' + fill } : {}), ...(/^none/.test(css.border || '') ? { border: false } : {}) });
                    continue;
                }
                if (SKIP.has(name) || css.display === 'none') continue;
                const inner = inlineProps(name, css, c, props);
                const heading = /^h([1-6])$/.exec(name);
                if (c.attrs['data-field']) {
                    runs.push({ ...inner, field: c.attrs['data-field'] });
                } else if (c.attrs['data-note'] !== undefined) {
                    runs.push({ note: c.attrs['data-note'] });
                } else if (c.attrs['data-toc'] !== undefined) {
                    flush(p);
                    out.push({ type: 'toc', levels: Number(c.attrs['data-toc']) || 3 });
                } else if (name === 'br') {
                    if (/always|page/.test(css['page-break-before'] || css['break-before'] || '')) {
                        flush(p);
                        out.push({ type: 'pageBreak' });
                    } else {
                        runs.push({ ...props, text: '\n', pre: true });
                    }
                } else if (name === 'img') {
                    const image = imageRun(c, css, options);
                    if (image) runs.push(props.link ? { ...image, link: props.link } : image);
                } else if (heading || BLOCK.has(name)) {
                    flush(p);
                    const q = blockProps(name, css, c, p);
                    if (/always|page/.test(css['page-break-before'] || css['break-before'] || '')) out.push({ type: 'pageBreak' });
                    if (heading) {
                        q.type = 'heading';
                        q.level = Number(heading[1]);
                    } else if (name !== 'p') {
                        delete q.id;
                    }
                    if (name === 'dd') q.indent = (q.indent || 0) + 36;
                    walk(c, inner, q);
                    flush(q);
                    if (/always|page/.test(css['page-break-after'] || css['break-after'] || '')) out.push({ type: 'pageBreak' });
                } else if (name === 'ul' || name === 'ol') {
                    flush(p);
                    const list = { type: 'list', ordered: name === 'ol', items: [] };
                    if (Number(c.attrs.start) >= 0 && c.attrs.start) list.start = Number(c.attrs.start);
                    if (name === 'ol' && /^[aAiI]$/.test(c.attrs.type || '')) list.format = c.attrs.type;
                    for (const li of kids(c)) {
                        if (li.name === 'li') list.items.push({ blocks: htmlBlocks(li, inlineProps('li', cssOf(li), li, inner), {}, options) });
                        else if ((li.name === 'ul' || li.name === 'ol') && list.items.length) list.items[list.items.length - 1].blocks.push(...htmlBlocks({ children: [li] }, inner, {}, options));
                    }
                    if (list.items.length) out.push(list);
                } else if (name === 'table') {
                    flush(p);
                    const table = htmlTable(c, inner, options);
                    if (table.rows.length) out.push(table);
                } else if (name === 'pre') {
                    flush(p);
                    out.push({ type: 'code', text: textOf(c).replace(/^\n|\n$/g, '') });
                } else if (name === 'blockquote') {
                    flush(p);
                    out.push({ type: 'quote', blocks: htmlBlocks(c, inner, {}, options) });
                } else if (name === 'hr') {
                    flush(p);
                    out.push({ type: 'rule' });
                } else {
                    walk(c, inner, p);
                }
            }
        };
        walk(root, props, para);
        flush(para);
        return out;
    };
    const fromHTML = (html, options = {}) => {
        const blocks = htmlBlocks(office.parseHtml(String(html)), {}, {}, options);
        while (blocks.length && blocks[blocks.length - 1].type === 'section') blocks.pop();
        return blocks.filter((b, i) => !(b.type === 'section' && blocks[i + 1] && blocks[i + 1].type === 'section'));
    };

    // ---- HTML out -------------------------------------------------------------------------

    const base64 = (bytes) => {
        const view = new Uint8Array(bytes.buffer || bytes, bytes.byteOffset || 0, bytes.byteLength);
        let s = '';
        for (let i = 0; i < view.length; i += 8192) s += String.fromCharCode.apply(null, view.subarray(i, i + 8192));
        return globalThis.btoa(s);
    };
    const cssText = (o) => {
        const s = Object.keys(o).filter((k) => o[k] !== undefined && o[k] !== '').map((k) => k + ':' + o[k]).join(';');
        return s ? { style: s } : {};
    };
    const pt = (v) => v === undefined ? undefined : v + 'pt';
    const htmlRuns = (runs) => runsOf(runs).map((r) => {
        if (r.note !== undefined) return el('sup', { 'data-note': runsOf(r.note).map((n) => n.text || '').join('') }, '*');
        let s;
        if (r.image !== undefined) {
            const info = typeof r.image === 'string' ? null : office.imageInfo(r.image);
            s = '<img' + office.el('x', { src: info ? 'data:image/' + info.type + ';base64,' + base64(r.image) : r.image, alt: r.alt || '', width: r.width && Math.round(r.width), height: r.height && Math.round(r.height) }).slice(2, -2) + '>';
        } else if (r.math !== undefined || r.latex !== undefined) {
            const { tree, display } = office.math.formula(r);
            s = office.math.toMathML(tree, display);
        } else if (office.doc.isCheck(r)) {
            s = '<input type="checkbox"' + (r.check ? ' checked=""' : '') + ' disabled="">';
        } else if (r.field) {
            s = el('span', { 'data-field': r.field }, '1');
        } else {
            s = esc(r.text === undefined ? '' : r.text).replace(/\r?\n/g, '<br>');
        }
        const css = cssText({
            color: r.color, 'background-color': r.background, 'font-size': pt(r.size), 'font-family': r.font && (/^[\w-]+$/.test(r.font) ? r.font : "'" + r.font.replace(/['\\;]/g, '') + "'"),
            'font-variant': r.smallCaps ? 'small-caps' : undefined, 'text-transform': r.caps ? 'uppercase' : undefined, 'font-weight': r.bold === false ? 'normal' : undefined,
        });
        if (css.style) s = el('span', css, s);
        if (r.code) s = '<code>' + s + '</code>';
        if (r.script) s = r.script === 'sub' ? '<sub>' + s + '</sub>' : '<sup>' + s + '</sup>';
        if (r.strike) s = '<s>' + s + '</s>';
        if (r.underline) s = '<u>' + s + '</u>';
        if (r.italic) s = '<em>' + s + '</em>';
        if (r.bold) s = '<strong>' + s + '</strong>';
        for (const c of r.changes || []) if (c.kind !== 'format') s = el(c.kind === 'insert' || c.kind === 'moveTo' ? 'ins' : 'del', { 'data-author': c.author || '', datetime: office.doc.stamp(c.date) }, s);
        return r.link ? el('a', { href: r.link }, s) : s;
    }).join('');
    const tag = (name, attrs, inner) => el(name, attrs, inner || ' ').replace(/> <\/(\w+)>$/, '></$1>');
    const htmlBlock = (b) => {
        const look = { ...cssText({
            'text-align': b.align, 'margin-left': pt(b.indent), 'text-indent': pt(b.firstIndent), 'margin-top': pt(b.before), 'margin-bottom': pt(b.after), 'line-height': b.line, 'background-color': b.fill,
        }), id: b.id, 'data-style': b.style };
        switch (b.type) {
            case 'heading': return tag('h' + Math.min(6, Math.max(1, b.level || 1)), look, htmlRuns(b.runs !== undefined ? b.runs : b.text));
            case 'list': return tag(b.ordered ? 'ol' : 'ul', { start: b.start !== undefined && b.start !== 1 ? String(b.start) : undefined, type: b.format }, b.items.map((i) => {
                const blocks = listItem(i), first = blocks[0];
                const plain = first && first.type === 'paragraph' && first.runs && Object.keys(first).length === 2;
                return tag('li', {}, plain ? htmlRuns(first.runs) + blocks.slice(1).map(htmlBlock).join('') : blocks.map(htmlBlock).join(''));
            }).join('\n'));
            case 'table': {
                const rows = tableRows(b), row = (r) => tag('tr', {}, r.cells.map((c) => {
                    const o = c && typeof c === 'object' && !Array.isArray(c) ? c : {}, blocks = cellBlocks(c);
                    const one = blocks.length === 1 && blocks[0].type === 'paragraph' && Object.keys(blocks[0]).every((k) => k === 'type' || k === 'runs' || k === 'align') ? blocks[0] : null;
                    return tag(r.header || o.header ? 'th' : 'td', {
                        colspan: o.colspan > 1 ? o.colspan : undefined, rowspan: o.rowspan > 1 ? o.rowspan : undefined,
                        ...cssText({ 'text-align': o.align || (one && one.align) || undefined, 'vertical-align': o.valign, 'background-color': o.fill }),
                    }, one ? htmlRuns(one.runs) : blocks.map(htmlBlock).join(''));
                }).join(''));
                const head = rows.filter((r) => r.header), body = rows.filter((r) => !r.header);
                return tag('table', b.border === false ? { style: 'border:none' } : {}, [
                    b.caption && el('caption', {}, esc(b.caption)), b.widths && el('colgroup', {}, b.widths.map((w) => '<col style="width:' + w + 'pt">')),
                    head.length && el('thead', {}, head.map(row)), el('tbody', {}, body.map(row).join('\n'))].filter((x) => x).join('\n'));
            }
            case 'code': return el('pre', {}, '<code>' + esc(b.text || '') + '</code>');
            case 'quote': return tag('blockquote', {}, blocksOf(b.blocks || b.runs || b.text).map(htmlBlock).join(''));
            case 'rule': return '<hr>';
            case 'pageBreak': return '<br style="page-break-before:always">';
            case 'toc': return tag('nav', { 'data-toc': b.levels || 3 }, '');
            case 'columnBreak': return '<div style="break-before:column"></div>';
            case 'textbox': return tag('div', { 'data-box': b.float || 'inline', ...cssText({
                width: pt(b.width), 'min-height': pt(b.height), float: b.float === 'left' || b.float === 'right' ? b.float : undefined, 'background-color': b.fill, border: b.border === false ? 'none' : '0.5pt solid ' + (typeof b.border === 'string' ? b.border : '#000'), padding: '4pt 7pt',
            }) }, b.blocks.map(htmlBlock).join(''));
            case 'image': return '<p>' + htmlRuns([{ ...b, image: b.image !== undefined ? b.image : b.data }]) + '</p>';
            default: return tag('p', look, htmlRuns(b.runs !== undefined ? b.runs : b.text));
        }
    };
    // Blocks as `html` writes each, those of a section with columns in an element that has them.
    const sectioned = (blocks, columns, html) => {
        const out = [];
        let open = { columns }, inside = [];
        const close = () => {
            const { count, gap, line } = office.doc.columnsOf(open.columns), body = inside.join('\n');
            inside = [];
            if (body) out.push(count > 1 ? '<div data-columns="' + count + '" style="column-count:' + count + ';column-gap:' + gap + 'pt' + (line ? ';column-rule:0.5pt solid #000' : '') + '">\n' + body + '\n</div>' : body);
        };
        for (const b of blocks) {
            if (b.type !== 'section') {
                inside.push(html(b));
                continue;
            }
            close();
            if (b.start !== 'continuous' && out.length) out.push(html({ type: 'pageBreak' }));
            open = b;
        }
        close();
        return out.join('\n');
    };
    const toHTML = (content, options = {}) => {
        const said = content && content.blocks && !content.type ? content : {}, language = options.language || said.language;
        const blocks = office.doc.settle(content && content.blocks ? content.blocks : blocksOf(content), ['math', 'check', 'section', 'textbox', ...(options.changes ? ['changes'] : [])], said.numbering);
        const body = sectioned(blocks, content && content.blocks ? content.columns : undefined, htmlBlock);
        if (!options.page) return body;
        const title = content && content.properties && content.properties.title || '';
        return '<!DOCTYPE html>\n<html' + (language ? ' lang="' + esc(language) + '"' : '') + '><head><meta charset="utf-8"><title>' + esc(title) + '</title><style>table{border-collapse:collapse}td,th{border:1px solid #bbb;padding:4px 8px}</style></head>\n<body>\n' + body + '\n</body></html>\n';
    };
    const plainText = (content) => {
        const one = (b) => {
            if (b.type === 'list') return b.items.map((i, n) => (b.ordered ? (b.start || 1) + n + '. ' : '- ') + listItem(i).map(one).join('\n').replace(/\n/g, '\n  ')).join('\n');
            if (b.type === 'table') return tableRows(b).map((r) => r.cells.map((c) => cellBlocks(c).map(one).join(' ')).join('\t')).join('\n');
            if (b.type === 'quote') return blocksOf(b.blocks || b.runs || b.text).map(one).join('\n');
            if (b.type === 'code') return b.text || '';
            return runsOf(b.runs !== undefined ? b.runs : b.text).map((r) => r.text || '').join('');
        };
        return office.doc.settle(content && content.blocks ? content.blocks : blocksOf(content), [], content && content.blocks && !content.type ? content.numbering : undefined).map(one).join('\n');
    };

    // ---- docx out ---------------------------------------------------------------------------

    const TYPE = 'application/vnd.openxmlformats-officedocument.wordprocessingml.';
    const twips = (v) => Math.round(v * 20);
    const val = (name, v) => el(name, { 'w:val': String(v) });
    const toggle = (name, v) => v === undefined ? '' : v ? '<' + name + '/>' : val(name, 0);
    const styleKey = (name) => String(name).replace(/[^A-Za-z0-9\u0080-\uffff]/g, '').toLowerCase();
    const bookmark = (id) => String(id).replace(/[^A-Za-z0-9_]/g, '_').replace(/^(?=\d)/, '_').slice(0, 40);

    const heading = (size, before) => ({ font: 'Calibri Light', size, color: '#2F5496', before, after: 4, keepNext: true });
    const STYLES = {
        Normal: { font: 'Calibri', size: 11, after: 8, line: 1.08 },
        'heading 1': heading(16, 18), 'heading 2': heading(13, 12), 'heading 3': heading(12, 10),
        'heading 4': { ...heading(11, 8), italic: true }, 'heading 5': heading(11, 6), 'heading 6': { ...heading(11, 6), italic: true },
        Title: { font: 'Calibri Light', size: 28, after: 6 }, Subtitle: { size: 14, color: '#595959', after: 12 },
        'List Paragraph': { after: 3 }, Quote: { italic: true, color: '#404040', indent: 28, before: 6, after: 6 },
        'Code Block': { font: 'Consolas', size: 9.5, fill: '#F2F2F2', before: 4, after: 8, line: 1 },
        caption: { italic: true, size: 9, color: '#44546A', after: 6, keepNext: true }, header: { after: 0, line: 1 }, footer: { after: 0, line: 1 },
        'footnote text': { size: 10, after: 0, line: 1 }, 'toc 1': { after: 5 }, 'toc 2': { after: 5, indent: 11 }, 'toc 3': { after: 5, indent: 22 },
        Hyperlink: { character: true, color: '#0563C1', underline: true }, Code: { character: true, font: 'Consolas', size: 10 },
        'footnote reference': { character: true, script: 'super' },
    };
    const SIZES = { a3: [841.9, 1190.55], a4: [595.3, 841.9], a5: [419.55, 595.3], letter: [612, 792], legal: [612, 1008] };
    const FORMATS = { bullet: ['bullet'], box: ['none'], 1: ['decimal', 'lowerLetter', 'lowerRoman'], a: ['lowerLetter'], A: ['upperLetter'], i: ['lowerRoman'], I: ['upperRoman'] };

    const runProperties = (r, styleId) => {
        const x = [
            styleId && val('w:rStyle', styleId), r.font && el('w:rFonts', { 'w:ascii': r.font, 'w:hAnsi': r.font, 'w:eastAsia': r.font, 'w:cs': r.font }),
            toggle('w:b', r.bold), toggle('w:i', r.italic), toggle('w:caps', r.caps), toggle('w:smallCaps', r.smallCaps), toggle('w:strike', r.strike),
            r.color && val('w:color', needColor(r.color, 'doc')), r.size && val('w:sz', Math.round(r.size * 2)) + val('w:szCs', Math.round(r.size * 2)),
            r.underline !== undefined && val('w:u', r.underline ? 'single' : 'none'),
            r.background && el('w:shd', { 'w:val': 'clear', 'w:color': 'auto', 'w:fill': needColor(r.background, 'doc') }),
            r.script && val('w:vertAlign', r.script === 'sub' ? 'subscript' : 'superscript'),
        ].filter((s) => s).join('');
        return x ? '<w:rPr>' + x + '</w:rPr>' : '';
    };
    // `more`: { style, num: [id, level], outline, rule }, and XML to go in as it is:
    // `numbers`, a w:numPr, and `tail`, what a w:pPr ends with.
    const paragraphProperties = (p, more = {}) => {
        const spacing = p.before !== undefined || p.after !== undefined || p.line !== undefined;
        if (p.align && !/^(left|center|right|justify)$/.test(p.align)) throw new TypeError("doc: align is left, center, right or justify, not '" + p.align + "'");
        const x = [
            more.style && val('w:pStyle', more.style), p.keepNext && '<w:keepNext/>', p.pageBreakBefore && '<w:pageBreakBefore/>',
            more.num ? el('w:numPr', {}, val('w:ilvl', more.num[1]) + val('w:numId', more.num[0])) : more.numbers,
            more.rule && '<w:pBdr><w:bottom w:val="single" w:sz="6" w:space="1" w:color="A6A6A6"/></w:pBdr>',
            p.fill && el('w:shd', { 'w:val': 'clear', 'w:color': 'auto', 'w:fill': needColor(p.fill, 'doc') }),
            spacing && el('w:spacing', {
                'w:before': p.before === undefined ? undefined : String(twips(Math.max(0, p.before))), 'w:after': p.after === undefined ? undefined : String(twips(Math.max(0, p.after))),
                'w:line': p.line ? Math.round(p.line * 240) : undefined, 'w:lineRule': p.line ? 'auto' : undefined,
            }),
            (p.indent !== undefined || p.firstIndent) && el('w:ind', {
                'w:left': p.indent === undefined ? undefined : String(twips(p.indent)), 'w:firstLine': p.firstIndent > 0 ? twips(p.firstIndent) : undefined, 'w:hanging': p.firstIndent < 0 ? twips(-p.firstIndent) : undefined,
            }),
            p.align && val('w:jc', p.align === 'justify' ? 'both' : p.align), more.outline !== undefined && val('w:outlineLvl', more.outline), more.tail,
        ].filter((s) => s).join('');
        return x ? '<w:pPr>' + x + '</w:pPr>' : '';
    };

    // What stands last in a cell, a header or a text box must be a paragraph.
    const filled = (xml) => /(<\/w:p>|<w:p(\s[^<>]*)?\/>)(<w:(bookmark|commentRange|perm)(Start|End)[^<>]*\/>)*$/.test(xml) ? xml : xml + '<w:p/>';

    // Writes a new package. What `read` tied to its blocks is only used by the
    // writer of office_doc_keep.js, through `keep`, `from` and `listFrom`.
    class DocWriter {
        constructor(options) {
            this.options = options;
            this.pkg = new Package.Writer();
            this.main = this.part = 'word/document.xml';
            this.listed = new Map();  // captions a list of figures lists, to their bookmarks
            this.styles = new Map();  // by key: { id, name, look }
            for (const name in STYLES) this.style(name, STYLES[name]);
            for (const name in options.styles || {}) this.style(name, options.styles[name]);
            this.abstracts = [];
            this.nums = [];
            this.notes = [];
            this.marks = new Set();
            this.contents = new Map();  // headings a table of contents lists, to their bookmarks
            this.ids = this.numBase = this.abstractBase = this.noteBase = 0;  // the highest ids in use
            this.edits = [];
        }
        // { lead, xml, count, origin, ... } when list[i] came from the file being rewritten.
        keep() { return null; }
        // Where a run, row or cell came from, in the part now written.
        from() { return null; }
        listFrom() { return null; }
        // The content control, or the field with settings, that a run is in there.
        controlOf() { return null; }
        // The XML of rows or cells, inside the controls that were around them.
        around(items, xmls) { return xmls.join(''); }
        tableStyle(id) { return id; }
        style(name, look) {
            const key = styleKey(name), have = this.styles.get(key);
            if (!key) throw new TypeError("doc: '" + name + "' cannot be a style's name");
            if (have) have.look = { ...have.look, ...look };
            else this.styles.set(key, { id: String(name).replace(/[^A-Za-z0-9]/g, '').replace(/^[a-z]/, (c) => c.toUpperCase()) || 'Style' + (this.styles.size + 1), name, look: { ...look } });
        }
        styleId(name) {
            const s = this.styles.get(styleKey(name));
            if (!s) throw new TypeError("doc: there is no style '" + name + "'; give it in options.styles");
            return s.id;
        }
        relate(type, target, options) { return this.pkg.relate(this.part, type, target, options); }

        runs(list, base, width) {
            let out = '';
            const all = runsOf(list), done = new Set(), controls = new Map(all.map((x) => [x, this.controlOf(x)]));
            for (const given of all) {
                const control = controls.get(given);
                if (control) {
                    if (!done.has(control)) out += this.controlled(control, all.filter((x) => controls.get(x) === control), base, width);
                    done.add(control);
                    continue;
                }
                const r = { ...base, ...given }, o = this.from(given), put = (xml) => { out += this.commented(r, xml); };
                if (o && o.node) {
                    if (done.has(o)) continue;
                    if (o.box || office.doc.runSig(all.filter((x) => tied(x) === o)) === o.sig) {
                        done.add(o);
                        put(this.linked(r.link, this.changed(r, this.piece(o))));
                        continue;
                    }
                    if (o.node.name === 'w:sdt') {
                        this.unbound(o.tree.raw(o.node), given.text);
                        const ticked = this.ticked(o, given);
                        if (ticked) {
                            done.add(o);
                            put(this.linked(r.link, this.changed(r, ticked)));
                            continue;
                        }
                    }
                }
                const same = o && !o.node && o.look === office.doc.runKey(given), special = this.special(r);
                let body, style = !same && r.style && this.styleId(r.style, 'character');
                if (special) {
                    put(special);
                    continue;
                }
                if (r.note !== undefined) {
                    const id = this.noteBase + this.notes.push(r.note);
                    put(this.changed(r, el('w:r', {}, runProperties({}, this.styleId('footnote reference', 'character')) + el('w:footnoteReference', { 'w:id': id }))));
                    continue;
                }
                if (r.image !== undefined) {
                    body = this.image(r, width);
                } else if (r.chart !== undefined) {
                    body = this.chart(r, width);
                } else if (r.field) {
                    const name = { page: 'PAGE', pages: 'NUMPAGES', date: 'DATE' }[r.field];
                    if (!name) throw new TypeError("doc: a field is page, pages or date, not '" + r.field + "'");
                    put(el('w:fldSimple', { 'w:instr': ' ' + name + ' ' }, this.changed(r, el('w:r', {}, this.looks(r, style) + '<w:t>' + (r.field === 'date' ? new Date().toLocaleDateString() : '1') + '</w:t>'))));
                    continue;
                } else {
                    const said = r.ref !== undefined ? this.survey.said(r) : r.text === undefined ? '' : r.text, name = office.doc.changesOf(r).some((c) => c.kind === 'delete') ? 'w:delText' : 'w:t';
                    body = String(said).split(/(\r?\n|\t)/).map((t) => t === '\t' ? '<w:tab/>' : /^\r?\n$/.test(t) ? '<w:br/>' : t ? textEl(name, t) : '').join('');
                }
                if (r.code && !style && !same) style = this.styleId('Code', 'character');
                if (r.link && !style && !same) style = this.styleId('Hyperlink', 'character');
                const look = r.image !== undefined || r.chart !== undefined ? '' : same ? o.tree.raw(o.props) : o && !o.node && o.look ? this.relookRun(o, r) : this.looks(r, style);
                put(this.linked(r.link, this.fielded(r, body || r.instr === undefined ? this.changed(r, el('w:r', {}, look + body)) : '')));
            }
            return out;
        }
        linked(link, run) {
            if (!link) return run;
            return el('w:hyperlink', { ...(link.startsWith('#') ? { 'w:anchor': bookmark(link.slice(1)) } : { 'r:id': this.relate('hyperlink', link, { external: true }) }), 'w:history': 1 }, run);
        }
        // An element of a paragraph as it was, but for the edits to its text boxes.
        piece({ tree, node, inRun, props }) {
            const xml = tree.raw(node, this.edits.filter((e) => e.from >= node.from && e.to <= node.to));
            return inRun ? el('w:r', {}, tree.raw(props) + xml) : xml;
        }
        image(r, width) {
            const m = this.pkg.image('word/', r.image, 'doc'), ratio = m.height / m.width;
            const px = (v) => v === undefined ? undefined : points(v) / 0.75;
            let w = px(r.width), h = px(r.height);
            if (!w) w = h ? h / ratio : m.width;
            if (!h) h = w * ratio;
            const most = width / 0.75;
            if (w > most) {
                h *= most / w;
                w = most;
            }
            const cx = Math.max(1, emu(w)), cy = Math.max(1, emu(h)), id = ++this.ids, name = 'Picture ' + id;
            return el('w:drawing', {}, el('wp:inline', { distT: '0', distB: '0', distL: '0', distR: '0' }, [
                el('wp:extent', { cx, cy }), el('wp:docPr', { id, name, descr: r.alt }), '<wp:cNvGraphicFramePr><a:graphicFrameLocks noChangeAspect="1"/></wp:cNvGraphicFramePr>',
                el('a:graphic', {}, el('a:graphicData', { uri: office.NS.pic }, el('pic:pic', {}, [
                    el('pic:nvPicPr', {}, el('pic:cNvPr', { id, name, descr: r.alt }) + '<pic:cNvPicPr/>'),
                    el('pic:blipFill', {}, el('a:blip', { 'r:embed': this.relate('image', m.part) }) + '<a:stretch><a:fillRect/></a:stretch>'),
                    el('pic:spPr', {}, el('a:xfrm', {}, '<a:off x="0" y="0"/>' + el('a:ext', { cx, cy })) + '<a:prstGeom prst="rect"><a:avLst/></a:prstGeom>'),
                ]))),
            ]));
        }
        mark(name, inner) {
            if (this.marks.has(name.toLowerCase())) return inner;
            this.marks.add(name.toLowerCase());
            const id = ++this.ids;
            return el('w:bookmarkStart', { 'w:id': id, 'w:name': name }) + inner + el('w:bookmarkEnd', { 'w:id': id });
        }
        // `at`: { width, run, para, num, level, style, where, first }: what a block is
        // inside of; `first` is what else holds for the first of several. A block
        // changed since it was read also has its `origin`, `edits` to its text
        // boxes, and `sameLook` when only its text is new.
        para(b, at, more = {}) {
            const o = at.origin;
            let props;
            if (at.sameLook) {
                props = o.tree.raw(o.props);
            } else {
                const p = { ...at.para, ...b };
                const fresh = () => {
                    const own = b.style ? this.styleId(b.style) : more.style || (at.num || at.level >= 0 ? this.styleId('List Paragraph') : at.style);
                    const indent = at.level >= 0 && !at.num && b.indent === undefined ? { indent: 36 * (at.level + 1) } : {};
                    return paragraphProperties({ ...p, ...indent }, { ...more, style: own, num: at.num, tail: this.paraTail(b, o) });
                };
                props = o && !('grid' in o) ? this.relookPara(o, b, p, at.here, fresh) : fresh();
            }
            this.edits = at.edits || [];
            const marked = o && b.id === o.id, all = runsOf(b.runs !== undefined ? b.runs : b.text);
            const side = (list) => list.map((x) => this.piece({ ...x, tree: o.tree })).join('');
            const cut = b.id ? this.labelEnd(all) : 0;  // what a bookmark is on: a caption's number, or all
            let inner = this.runs(cut ? all.slice(0, cut) : all, at.run, at.width);
            if (b.id && !marked) inner = this.mark(bookmark(b.id), inner);
            if (o) inner = side(o.starts.filter((x) => marked || !x.mark)) + inner + (marked ? side(o.ends.filter((x) => x.mark)) : '');
            if (cut) inner += this.runs(all.slice(cut), at.run, at.width);
            if (o) inner += side(o.ends.filter((x) => !x.mark));
            this.edits = [];
            const listed = this.contents.get(b) || this.listed.get(b);
            if (listed) inner = this.mark(listed, inner);
            if (at.field) inner = at.field[0] + inner + at.field[1];
            return el('w:p', {}, props + inner);
        }
        list(b, at) {
            const ticks = (i) => {
                const first = listItem(i)[0];
                return !!first && first.type === 'paragraph' && office.doc.isCheck(runsOf(first.runs)[0]);
            };
            const key = b.ordered ? String(b.format || 1) : (b.items || []).length && b.items.every(ticks) ? 'box' : 'bullet', o = this.listFrom(b);
            if (!(key in FORMATS)) throw new TypeError("doc: a list's format is 1, a, A, i or I, not '" + b.format + "'");
            let level = Math.min(8, (at.level === undefined ? -1 : at.level) + 1), num;
            if (o) {
                level = Math.min(8, Math.max(level, o.level));
                num = o.num;
            } else {
                let a = this.abstracts.indexOf(key);
                if (a < 0) a = this.abstracts.push(key) - 1;
                num = this.numBase + this.nums.push({ a, level, start: b.ordered ? (b.start === undefined ? 1 : b.start) : null });
            }
            return (b.items || []).map((i) => {
                const blocks = listItem(i), starts = blocks[0] && (blocks[0].type === 'paragraph' || blocks[0].type === 'heading');
                return this.blocks(starts ? blocks : [{ type: 'paragraph', runs: [] }, ...blocks], { ...at, level, num: undefined, where: 'more', first: { num: [num, level], where: 'num ' + num + ' ' + level } });
            }).join('');
        }
        table(t, at) {
            const rows = tableRows(t), placed = [], open = [];
            let count = 0;
            for (const row of rows) {
                const line = [];
                let c = 0;
                const carried = () => {
                    while (open[c]) {
                        const o = open[c];
                        line.push({ col: c, span: o.span, cell: o.cell, more: true, nth: o.nth++ });
                        if (--o.left === 0) open[c] = undefined;
                        c += o.span;
                    }
                };
                for (const cell of row.cells || []) {
                    carried();
                    const o = cell && typeof cell === 'object' && !Array.isArray(cell) ? cell : {};
                    let span = Math.max(1, Math.floor(o.colspan || 1));
                    for (let k = 1; k < span; k++) if (open[c + k]) span = k;
                    const down = Math.max(1, Math.floor(o.rowspan || 1));
                    line.push({ col: c, span, cell, first: down > 1 });
                    if (down > 1) open[c] = { span, cell, left: down - 1, nth: 0 };
                    c += span;
                }
                for (; c < open.length; c++) {
                    if (!open[c]) continue;
                    carried();
                    c--;
                }
                for (const x of line) count = Math.max(count, x.col + x.span);
                placed.push(line);
            }
            if (!count) throw new TypeError('doc: a table needs rows with cells');
            if (count > 63) throw new RangeError('doc: a table has at most 63 columns');
            const given = (t.widths || []).slice(0, count).map((w) => points(w, 'pt'));
            while (given.length < count) given.push(undefined);
            const known = given.reduce((s, w) => s + (w || 0), 0), missing = given.filter((w) => !w).length;
            const share = missing ? Math.max(18, (at.width - known) / missing) : 0;
            let widths = given.map((w) => w || share);
            const total = widths.reduce((s, w) => s + w, 0), was = at.origin && 'grid' in at.origin ? at.origin : null, { tableLook, cellLook } = office.doc;
            const sameGrid = was && was.grid && was.columns === count && was.widths === sig(t.widths);
            if (total > at.width + 1 && !sameGrid) widths = widths.map((w) => w * at.width / total);
            const wide = (c, n) => widths.slice(c, c + n).reduce((s, w) => s + w, 0);
            const cellXml = (x, row) => {
                const o = x.cell && typeof x.cell === 'object' && !Array.isArray(x.cell) ? x.cell : {}, width = wide(x.col, x.span);
                const from = this.from(o), size = el('w:tcW', { 'w:w': twips(width), 'w:type': 'dxa' }), then = from && x.more && from.more[x.nth], held = then ? then.props : from && from.props, old = kid(held, 'w:tcW');
                const looks = (o, span, first, more) => el('w:tcPr', {}, [
                    size, span > 1 && val('w:gridSpan', span), first ? val('w:vMerge', 'restart') : more && '<w:vMerge/>',
                    o.fill && el('w:shd', { 'w:val': 'clear', 'w:color': 'auto', 'w:fill': needColor(o.fill, 'doc') }), o.valign && val('w:vAlign', o.valign === 'middle' ? 'center' : o.valign),
                ]);
                let props;
                if (!from || (x.more && !then)) {
                    props = looks(o, x.span, x.first, x.more);
                } else if (from.look === cellLook(o)) {
                    props = from.tree.raw(held, old && !sameGrid ? [{ from: old.from, to: old.to, xml: size }] : []);
                } else {
                    const was = JSON.parse(from.look), span = was.colspan || 1;
                    props = this.relook('w:tcPr', { tree: from.tree, props: held }, looks(was, span, !x.more && was.rowspan > 1, x.more), looks(o, x.span, x.first, x.more), sameGrid && span === x.span ? {} : { 'w:tcW': size });
                }
                const inside = { width: Math.max(9, width - 10.8), para: o.align ? { align: o.align } : {}, run: { ...at.run, ...(o.header && !row.header ? { bold: true } : {}) } };
                return (x.more || !from ? '' : this.beside(from, 'lead')) + el('w:tc', {}, props + filled(then ? from.tree.raws(then.nodes) : x.more ? '' : this.blocks(cellBlocks(x.cell), inside)));
            };
            const xml = this.around(rows, placed.map((line, i) => {
                const last = line.sort((a, b) => a.col - b.col)[line.length - 1], o = this.from(rows[i]), same = o && o.look === sig([!!rows[i].header, rows[i].changes]), changes = o ? '' : this.rowChanges(rows[i]);
                const short = o && (kid(o.props, 'w:gridBefore') || kid(o.props, 'w:gridAfter'));
                for (let c = last ? last.col + last.span : 0; c < count && !short; c++) line.push({ col: c, span: 1, cell: null });
                const looks = same ? o.tree.raw(o.props) : o ? this.relookRow(o, rows[i]) : rows[i].header || changes ? el('w:trPr', {}, (rows[i].header ? '<w:cantSplit/><w:tblHeader/>' : '') + changes) : '';
                const cells = this.around(line.map((x) => x.more ? null : x.cell), line.map((x) => cellXml(x, rows[i])));
                return o ? this.beside(o, 'lead') + el('w:tr', {}, o.tree.raw(o.except) + looks + cells + this.beside(o, 'tail')) : el('w:tr', {}, looks + cells);
            })) + (was && was.tail ? this.beside(was, 'tail') : '');
            const caption = t.caption ? this.para({ type: 'paragraph', runs: [t.caption] }, { ...at, num: undefined, level: undefined, origin: undefined }, { style: this.styleId('caption') }) : '';
            const indent = at.level >= 0 ? el('w:tblInd', { 'w:w': 720 * (at.level + 1), 'w:type': 'dxa' }) : '';
            return caption + el('w:tbl', {}, [
                was && was.props ? (was.look === tableLook(t) ? was.tree.raw(was.props) : this.relookTable(was, t)) : el('w:tblPr', {}, [
                    val('w:tblStyle', this.tableStyle(t.border === false ? 'TablePlain' : 'TableGrid')), el('w:tblW', { 'w:w': widths.reduce((s, w) => s + twips(w), 0), 'w:type': 'dxa' }),
                    t.align && val('w:jc', t.align), indent, '<w:tblLayout w:type="fixed"/>',
                    el('w:tblLook', { 'w:val': rows[0].header ? '0420' : '0400', 'w:firstRow': rows[0].header ? '1' : '0', 'w:lastRow': '0', 'w:firstColumn': '0', 'w:lastColumn': '0', 'w:noHBand': '0', 'w:noVBand': '1' }),
                ]),
                sameGrid ? was.tree.raw(was.grid) : el('w:tblGrid', {}, widths.map((w) => el('w:gridCol', { 'w:w': twips(w) }))), xml,
            ]);
        }
        toc(b, at) {
            const levels = Math.max(1, Math.min(9, b.levels || 3)), chars = (type, more) => '<w:r><w:fldChar w:fldCharType="' + type + '"/>' + (more || '') + '</w:r>';
            const begin = chars('begin') + '<w:r><w:instrText xml:space="preserve"> TOC \\o "1-' + levels + '" \\h \\z \\n </w:instrText></w:r>' + chars('separate');
            const lines = [...this.contents].filter(([h]) => (h.level || 1) <= levels);
            const title = b.title ? this.para({ type: 'paragraph', runs: [{ text: b.title, bold: true, size: 14 }] }, at) : '';
            if (!lines.length) return title;
            return title + lines.map(([h, name], i) => {
                const text = runsOf(h.runs !== undefined ? h.runs : h.text).map((r) => r.text || '').join(''), number = this.survey.heads.get(h);
                const link = el('w:hyperlink', { 'w:anchor': name, 'w:history': 1 }, el('w:r', {}, (number ? textEl('w:t', number) + '<w:tab/>' : '') + textEl('w:t', text)));
                return el('w:p', {}, el('w:pPr', {}, val('w:pStyle', this.styleId('toc ' + Math.min(3, h.level || 1)))) + (i ? '' : begin) + link + (i === lines.length - 1 ? chars('end') : ''));
            }).join('');
        }
        block(b, at) {
            switch (b.type) {
                case 'paragraph': return this.para(b, at);
                case 'heading': {
                    const level = b.level === undefined ? 1 : b.level;
                    if (!(level >= 1 && level <= 6)) throw new RangeError('doc: a heading is of level 1 to 6, not ' + level);
                    return this.para(b, at, { style: this.styleId('heading ' + level), numbers: this.headNumbers(b, level) });
                }
                case 'list': return this.list(b, at);
                case 'table': return this.table(b, at);
                case 'quote': return this.blocks(blocksOf(b.blocks || b.runs || b.text), { ...at, style: this.styleId('Quote'), where: 'quote' });
                case 'code': return this.para({ runs: [{ text: b.text || '' }], ...(b.style ? { style: b.style } : {}) }, at, { style: this.styleId('Code Block') });
                case 'rule': return el('w:p', {}, paragraphProperties({}, { rule: true }));
                case 'pageBreak': return '<w:p><w:r><w:br w:type="page"/></w:r></w:p>';
                case 'image': return this.para({ align: b.align, runs: [{ ...b, type: undefined, image: b.image !== undefined ? b.image : b.data }] }, at);
                case 'toc': return this.toc(b, at);
            }
            const xml = this.other(b, at);
            if (xml === null) throw new TypeError("doc: there is no block of type '" + b.type + "'; there are paragraph, heading, list, table, image, quote, code, rule, pageBreak, toc, caption, figures, math, chart, textbox, section and columnBreak");
            return xml;
        }
        blocks(list, at) {
            let out = '', until = -1, field = null;  // the listing that goes on to list[until]
            const listed = (b, as) => !!b && b.type === 'paragraph' && !!b.listing && (!as || sig(b.listing) === sig(as.listing));
            for (let i = 0; i < list.length;) {
                const here = { ...at, first: undefined, field: undefined, ...(i ? {} : at.first) };
                if (i > until && listed(list[i])) {
                    for (until = i; listed(list[until + 1], list[i]);) until++;
                    // One whose lines are the file's own has its field already.
                    field = list.slice(i, until + 1).some((b) => this.from(b)) ? null : this.listingField(list[i].listing);
                    if (field) here.field = [field.begin, i === until ? field.end : ''];
                } else if (field && i === until) here.field = ['', field.end];
                const k = this.keep(list, i, here) || { count: 1 };
                const xml = k.xml !== undefined ? k.xml : this.block(list[i], { ...here, origin: k.origin, edits: k.edits, sameLook: k.sameLook, here: k.here });
                // Word joins tables that touch.
                if (out.endsWith('</w:tbl>') && !k.lead && /^<w:tbl[\s>]/.test(xml)) out += '<w:p/>';
                out += (k.lead || '') + xml + (k.tail || '');
                i += k.count;
            }
            return out;
        }

        page(p = {}) {
            const size = Array.isArray(p.size) ? p.size.map((v) => points(v, 'pt')) : SIZES[String(p.size || 'a4').toLowerCase()];
            if (!size || !(size[0] > 0 && size[1] > 0)) throw new TypeError("doc: a page's size is A3, A4, A5, Letter, Legal or [width, height]");
            const flip = p.landscape && size[0] < size[1], w = flip ? size[1] : size[0], h = flip ? size[0] : size[1];
            const m = p.margin, side = (k) => {
                const v = m && typeof m === 'object' ? m[k] : m, n = v === undefined ? 72 : points(v, 'pt');
                if (n === undefined) throw new TypeError("doc: the margin '" + v + "' is not a length");
                return n;
            };
            return { w, h, top: side('top'), right: side('right'), bottom: side('bottom'), left: side('left') };
        }
        // A header or footer; `{page}` and `{pages}` in its text are the numbers.
        edge(kind, content, width) {
            const part = this.pkg.free('word/' + kind, '.xml');
            this.pkg.add(part, '', TYPE + kind + '+xml');
            this.pkg.parts.get(part).data = this.root('w:' + (kind === 'header' ? 'hdr' : 'ftr'), this.edgeBody(part, kind, content, width));
            return this.relate(kind, part);
        }
        edgeBody(part, kind, content, width) {
            const fields = (blocks) => blocks.map((b) => b.runs || b.text !== undefined ? { ...b, runs: runsOf(b.runs !== undefined ? b.runs : b.text).flatMap((r) => r.text === undefined ? [r]
                : String(r.text).split(/(\{pages?\})/).filter((t) => t).map((t) => t === '{page}' ? { ...r, text: undefined, field: 'page' } : t === '{pages}' ? { ...r, text: undefined, field: 'pages' } : { ...r, text: t })) } : b);
            const was = this.part;
            this.part = part;
            const body = this.blocks(fields(contentOf(content, this.options.base)), { width, style: this.styleId(kind), para: {}, run: {} });
            this.part = was;
            return filled(body);
        }
        styleXml({ id, name, look }) {
            const level = /^heading ?([1-6])$/i.exec(name), builtin = styleKey(name) in BUILTIN;
            if (look.character)
                return el('w:style', { 'w:type': 'character', 'w:customStyle': builtin ? undefined : 1, 'w:styleId': id }, val('w:name', name) + '<w:uiPriority w:val="99"/><w:unhideWhenUsed/>' + runProperties(look));
            const first = id === 'Normal', normal = first ? '' : this.styleId('Normal');
            return el('w:style', { 'w:type': 'paragraph', 'w:default': first ? 1 : undefined, 'w:customStyle': builtin ? undefined : 1, 'w:styleId': id }, [
                val('w:name', level ? 'heading ' + level[1] : name), !first && val('w:basedOn', look.basedOn && look.basedOn !== name ? this.styleId(look.basedOn) : normal),
                (level || name === 'Title') && val('w:next', normal), '<w:qFormat/>',
                first ? '' : paragraphProperties(look, { outline: level ? Number(level[1]) - 1 : undefined, numbers: level && this.styleNumbers(Number(level[1])) }) + runProperties(look),
            ]);
        }
        stylesPart() {
            const normal = this.styles.get('normal').look, out = [...this.styles.values()].map((s) => this.styleXml(s));
            return HEAD + el('w:styles', xmlns('w'), [
                el('w:docDefaults', {}, el('w:rPrDefault', {}, this.spoken(runProperties(normal)) || '<w:rPr/>') + el('w:pPrDefault', {}, paragraphProperties(normal) || '<w:pPr/>')), ...out,
                '<w:style w:type="character" w:default="1" w:styleId="DefaultParagraphFont"><w:name w:val="Default Paragraph Font"/><w:uiPriority w:val="1"/><w:semiHidden/><w:unhideWhenUsed/></w:style>',
                '<w:style w:type="table" w:default="1" w:styleId="TableNormal"><w:name w:val="Normal Table"/><w:uiPriority w:val="99"/><w:semiHidden/><w:unhideWhenUsed/><w:tblPr><w:tblInd w:w="0" w:type="dxa"/><w:tblCellMar><w:top w:w="0" w:type="dxa"/><w:left w:w="108" w:type="dxa"/><w:bottom w:w="0" w:type="dxa"/><w:right w:w="108" w:type="dxa"/></w:tblCellMar></w:tblPr></w:style>',
                '<w:style w:type="numbering" w:default="1" w:styleId="NoList"><w:name w:val="No List"/><w:uiPriority w:val="99"/><w:semiHidden/><w:unhideWhenUsed/></w:style>',
                TABLES.TableGrid, TABLES.TablePlain,
            ]);
        }
        numbering() {
            const abstracts = this.abstracts.map((key, i) => typeof key === 'object' ? this.headingList(key, this.abstractBase + i) : el('w:abstractNum', { 'w:abstractNumId': String(this.abstractBase + i) }, '<w:multiLevelType w:val="hybridMultilevel"/>' + Array.from({ length: 9 }, (_, l) => {
                const formats = FORMATS[key], bullet = key === 'bullet';
                return el('w:lvl', { 'w:ilvl': String(l) }, [
                    '<w:start w:val="1"/>', val('w:numFmt', formats[l % formats.length]), key === 'box' && '<w:suff w:val="nothing"/>', val('w:lvlText', key === 'box' ? '' : bullet ? ['\u2022', '\u25E6', '\u25AA'][l % 3] : '%' + (l + 1) + '.'), '<w:lvlJc w:val="left"/>',
                    el('w:pPr', {}, el('w:ind', { 'w:left': 720 * (l + 1), 'w:hanging': 360 })), bullet && '<w:rPr><w:rFonts w:ascii="Calibri" w:hAnsi="Calibri" w:cs="Calibri" w:hint="default"/></w:rPr>',
                ]);
            }).join('')));
            const nums = this.nums.map((n, i) => el('w:num', { 'w:numId': this.numBase + i + 1 }, val('w:abstractNumId', this.abstractBase + n.a) + (n.start === null ? '' : el('w:lvlOverride', { 'w:ilvl': String(n.level) }, val('w:startOverride', n.start)))));
            return { abstracts: abstracts.join(''), nums: nums.join('') };
        }
        numberingPart() {
            const { abstracts, nums } = this.numbering();
            return HEAD + el('w:numbering', xmlns('w'), abstracts + nums);
        }
        // The footnotes met so far, for `part`, which their pictures and links are related to.
        noteList(part) {
            const was = this.part;
            this.part = part;
            const out = this.notes.map((note, i) => {
                const mark = el('w:r', {}, runProperties({}, this.styleId('footnote reference', 'character')) + '<w:footnoteRef/>') + '<w:r><w:t xml:space="preserve"> </w:t></w:r>';
                return el('w:footnote', { 'w:id': this.noteBase + i + 1 }, el('w:p', {}, el('w:pPr', {}, val('w:pStyle', this.styleId('footnote text'))) + mark + this.runs(runsOf(note).filter((r) => r.note === undefined), {}, 400)));
            }).join('');
            this.part = was;
            return out;
        }
        notesPart(part) {
            const line = (id, type, mark) => '<w:footnote w:type="' + type + '" w:id="' + id + '"><w:p><w:pPr><w:spacing w:after="0" w:line="240" w:lineRule="auto"/></w:pPr><w:r><w:' + mark + '/></w:r></w:p></w:footnote>';
            return this.root('w:footnotes', line(-1, 'separator', 'separator') + line(0, 'continuationSeparator', 'continuationSeparator') + this.noteList(part));
        }
        addNotes() {
            const part = this.pkg.add('word/footnotes.xml', '', TYPE + 'footnotes+xml');
            this.pkg.parts.get(part).data = this.notesPart(part);
            this.relate('footnotes', part);
        }
        // `body` and `sectionXml`, and what a run, a paragraph or a block has beside
        // this, are in office_doc_more.js.
        write(blocks) {
            const pkg = this.pkg, o = this.options, main = this.main;
            pkg.relate('', 'officeDocument', main);
            pkg.add(main, '', TYPE + 'document.main+xml');
            const body = this.body(blocks), section = this.sectionXml(this.sections.length - 1);
            pkg.parts.get(main).data = this.root('w:document', el('w:body', {}, body + section));
            if (this.notes.length) this.addNotes();
            this.writeComments(null, null);
            this.relate('styles', pkg.add('word/styles.xml', this.stylesPart(), TYPE + 'styles+xml'));
            if (this.nums.length) this.relate('numbering', pkg.add('word/numbering.xml', this.numberingPart(), TYPE + 'numbering+xml'));
            this.relate('settings', pkg.add('word/settings.xml', HEAD + el('w:settings', xmlns('w'), [
                '<w:defaultTabStop w:val="720"/><w:characterSpacingControl w:val="doNotCompress"/>', this.notes.length && '<w:footnotePr><w:footnote w:id="-1"/><w:footnote w:id="0"/></w:footnotePr>',
                '<w:compat><w:compatSetting w:name="compatibilityMode" w:uri="http://schemas.microsoft.com/office/word" w:val="15"/></w:compat>',
            ]), TYPE + 'settings+xml'));
            this.relate('theme', pkg.add('word/theme/theme1.xml', office.theme({ major: 'Calibri Light', minor: 'Calibri' }), 'application/vnd.openxmlformats-officedocument.theme+xml'));
            pkg.properties(o.properties, 'Microsoft Office Word');
            return pkg.bytes();
        }
    }
    const line = (n) => '<w:' + n + ' w:val="single" w:sz="4" w:space="0" w:color="A6A6A6"/>';
    const cells = '<w:tblInd w:w="0" w:type="dxa"/>', margins = '<w:tblCellMar><w:top w:w="40" w:type="dxa"/><w:left w:w="108" w:type="dxa"/><w:bottom w:w="40" w:type="dxa"/><w:right w:w="108" w:type="dxa"/></w:tblCellMar>';
    const tight = '<w:pPr><w:spacing w:before="0" w:after="0" w:line="240" w:lineRule="auto"/></w:pPr>', head = '<w:tblStylePr w:type="firstRow"><w:rPr><w:b/></w:rPr>';
    const TABLES = {
        TableGrid: '<w:style w:type="table" w:styleId="TableGrid"><w:name w:val="Table Grid"/><w:basedOn w:val="TableNormal"/>' + tight + '<w:tblPr>' + cells + '<w:tblBorders>' + ['top', 'left', 'bottom', 'right', 'insideH', 'insideV'].map(line).join('') + '</w:tblBorders>' + margins + '</w:tblPr>'
            + head + '<w:tcPr><w:shd w:val="clear" w:color="auto" w:fill="F2F2F2"/></w:tcPr></w:tblStylePr></w:style>',
        TablePlain: '<w:style w:type="table" w:customStyle="1" w:styleId="TablePlain"><w:name w:val="Table Plain"/><w:basedOn w:val="TableNormal"/>' + tight + '<w:tblPr>' + cells + margins + '</w:tblPr>' + head + '</w:tblStylePr></w:style>',
    };
    const BUILTIN = {};
    for (const name in STYLES) if (name !== 'Code' && name !== 'Code Block') BUILTIN[styleKey(name)] = true;

    // Content is HTML, blocks, or what `read` answered, whose page, styles, header
    // and footer are then used unless the options have others; the rest of that
    // file is taken over too. `extension` is that of the file to be written.
    const bytesFor = (content, options, extension) => {
        const read = content && typeof content === 'object' && !Array.isArray(content) && !content.type && content.blocks;
        if (!read) return new DocWriter(options).write(contentOf(content, options.base));
        const styles = { ...content.styles };
        for (const given in options.styles || {}) {
            const name = Object.keys(styles).find((s) => styleKey(s) === styleKey(given)) || given;
            styles[name] = { ...styles[name], ...options.styles[given] };
        }
        const o = { ...content, blocks: undefined, ...options, styles };
        return (office.doc.keeper(o, tied(content), extension) || new DocWriter(o)).write(blocksOf(content.blocks));
    };
    const toBytes = (content, options = {}) => bytesFor(content, options, 'docx');

    office.doc = { runsOf, blocksOf, sameLook, styleKey, STYLES, TABLES, DocWriter, TYPE, twips, filled, paragraphProperties, runProperties, listItem, tableRows, cellBlocks, bookmark, sectioned };
    globalThis.bro.doc = {
        read: (source, options = {}) => {
            const d = office.readDocument(source, options);
            Object.defineProperties(d, { html: { value: (options) => toHTML(d, options) }, text: { value: () => plainText(d) } });
            return d;
        },
        write: (path, content, options = {}) => {
            if (typeof path !== 'string') throw new TypeError('bro.doc.write: a path is needed');
            return office.deliver(bytesFor(content, options, path.slice(path.lastIndexOf('.') + 1).toLowerCase()), path);
        },
        toBytes, fromHTML, toHTML, toText: plainText,
    };
})();
