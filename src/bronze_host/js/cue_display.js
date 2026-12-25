// What a shown cue looks like: the ::cue and ::cue-region rules of the page's
// style sheets, over those of the file's STYLE blocks, on the nodes of the
// cue's text (docs/text-track-api.js).
//
// The nodes are matched as elements of a tree of their own, in no document.
// What comes of it goes to the element as runs of text, each with its style
// (host_text_tracks.cpp); where they are drawn is layout/cue_paint.cpp's. A
// font's size is told as so many times the size a cue has by itself, which is
// made of the video's height, and so many px.
(function () {
    'use strict';

    const g = globalThis;
    const M = g.__bro_media;
    const { report } = M.shared;

    // ---- the rules ---------------------------------------------------------

    // The parts of a list at its commas, but for those in brackets.
    function splitList(text) {
        const out = [];
        let depth = 0, from = 0;
        for (let i = 0; i < text.length; i++) {
            const c = text[i];
            if (c === '(' || c === '[') depth++;
            else if (c === ')' || c === ']') depth--;
            else if (c === ',' && depth === 0) {
                out.push(text.slice(from, i));
                from = i + 1;
            }
        }
        out.push(text.slice(from));
        return out;
    }

    function specificity(selector) {
        const s = selector.replace(/:(?:not|is|has)\(/g, ' ').replace(/\[[^\]]*\]/g, '.x').replace(/"[^"]*"/g, '');
        const count = (re) => (s.match(re) || []).length;
        return count(/#[\w-]+/g) * 10000 + count(/\.[\w-]+|(?:^|[^:]):[\w-]+/g) * 100 + count(/(?:^|[\s>+~(])[a-zA-Z][\w-]*/g);
    }

    // {of, region, on, weight} of one `video::cue(b)`; null when it is not such a selector.
    function cueSelector(text) {
        const s = text.trim();
        const at = s.search(/::cue(?![\w])/);
        if (at < 0) return null;
        const m = /^::cue(-region)?(?:\(([^]*)\))?$/.exec(s.slice(at));
        if (!m) return null;
        let of = s.slice(0, at);
        if (/[\s>+~]$/.test(of) && of.trim()) of += '*';
        const on = (m[2] || '').trim().replace(/:past\b/g, '[data-past]').replace(/:future\b/g, '[data-future]');
        return { of: of.trim(), region: !!m[1], on, weight: specificity(of) + specificity(on) };
    }

    // The rules for cues in `list`, those of the conditions that hold.
    function eachRule(list, tell) {
        for (const rule of list) {
            if (rule.selectorText !== undefined) {
                if (!rule.selectorText.includes('::cue')) continue;
                for (const one of splitList(rule.selectorText)) {
                    const selector = cueSelector(one);
                    if (selector) tell(selector, rule.style);
                }
            } else if (rule.cssRules && rule.type !== 7) {
                if (rule.type === 4 && !g.matchMedia(rule.conditionText).matches) continue;
                if (rule.type === 12 && g.CSS && !g.CSS.supports(rule.conditionText)) continue;
                eachRule(rule.cssRules, tell);
            }
        }
    }

    function matches(element, selector) {
        try { return element.matches(selector); } catch (e) { return false; }
    }

    // The declarations of a rule, by name: `font` and `background` as what they are made of.
    function declarations(style) {
        const out = [];
        for (const name of style) {
            const value = style.getPropertyValue(name);
            const important = style.getPropertyPriority(name) === 'important';
            if (name === 'font') {
                const m = /^(.*?)\s*((?:[\d.]+(?:px|em|rem|%|pt|vh|vw))|(?:x{0,2}-)?(?:small|large)|medium|smaller|larger)(?:\s*\/\s*(\S+))?\s+(.+)$/i.exec(value);
                if (!m) continue;
                const weight = /\b(bold|bolder|lighter|[1-9]00)\b/.exec(m[1]);
                out.push({ name: 'font-style', value: /italic|oblique/.test(m[1]) ? 'italic' : 'normal', important });
                out.push({ name: 'font-weight', value: weight ? weight[1] : 'normal', important });
                out.push({ name: 'font-size', value: m[2], important });
                out.push({ name: 'line-height', value: m[3] || 'normal', important });
                out.push({ name: 'font-family', value: m[4], important });
            } else if (name === 'background') {
                out.push({ name: 'background-color', value, important });
            } else if (name === 'outline') {
                const said = { 'outline-width': 'medium', 'outline-style': 'none', 'outline-color': 'currentcolor' };
                for (const part of value.match(/[^\s(]+(?:\([^)]*\))?/g) || []) {
                    if (/^(?:thin|medium|thick|[\d.]+[a-z]*)$/i.test(part)) said['outline-width'] = part;
                    else if (/^(?:none|hidden|auto|dotted|dashed|solid|double|groove|ridge|inset|outset)$/i.test(part)) said['outline-style'] = part;
                    else said['outline-color'] = part;
                }
                for (const long of Object.keys(said)) out.push({ name: long, value: said[long], important });
            } else if (name === 'text-decoration-line') {
                out.push({ name: 'text-decoration', value, important });
            } else {
                out.push({ name, value, important });
            }
        }
        return out;
    }

    // The rules of a track's STYLE blocks, and of the page: [{selector, decls, page}].
    function trackRules(track) {
        if (track.ruled !== track.styles) {
            track.ruled = track.styles;
            track.rules = [];
            for (const text of track.styles) {
                try {
                    const sheet = new g.CSSStyleSheet();
                    sheet.replaceSync(text);
                    eachRule(sheet.cssRules, (selector, style) => {
                        track.rules.push({ selector, decls: declarations(style), page: false });
                    });
                } catch (e) {
                    report(e);
                }
            }
        }
        return track.rules;
    }

    function pageRules(element) {
        const out = [];
        const doc = element.ownerDocument;
        for (const sheet of Array.from(doc.styleSheets).concat(Array.from(doc.adoptedStyleSheets || []))) {
            if (sheet.disabled) continue;
            const media = sheet.media && sheet.media.mediaText;
            if (media && !g.matchMedia(media).matches) continue;
            eachRule(sheet.cssRules, (selector, style) => {
                if (selector.of && !matches(element, selector.of)) return;
                out.push({ selector, decls: declarations(style), page: true });
            });
        }
        return out;
    }

    // What the rules say of `node`: name -> value, the strongest of each.
    // `whole` is for the cue itself, which `::cue` with nothing after it is about.
    function cascade(rules, node, region, whole, value) {
        const best = new Map();
        rules.forEach((rule, i) => {
            const s = rule.selector;
            if (s.region !== region || !(s.on ? matches(node, s.on) : whole)) return;
            for (const d of rule.decls) {
                // The page is over the file, but for what the file says is important.
                const rank = [d.important ? (rule.page ? 2 : 3) : rule.page ? 1 : 0, s.weight, i];
                const old = best.get(d.name);
                if (old && (old.rank[0] - rank[0] || old.rank[1] - rank[1] || old.rank[2] - rank[2]) > 0) continue;
                best.set(d.name, { rank, value: value(d.value) });
            }
        });
        const out = {};
        for (const [name, d] of best) if (!/^(inherit|unset|revert)$/.test(d.value)) out[name] = d.value;
        return out;
    }

    // ---- the nodes ---------------------------------------------------------

    // The element a cue's nodes are matched as, and the times in it. An
    // element knows what is before and after it: `after` is the first time
    // after its end, `before` the last before its start.
    function treeOf(cue) {
        if (cue.tree && cue.tree.version === cue.version) return cue.tree;
        const doc = g.document;
        const root = doc.createElement('cue-text');
        if (cue.id) root.id = cue.id;
        const times = [], all = [];
        const fill = (to, nodes) => {
            for (const n of nodes) {
                if (n.name === '#time') {
                    times.push(n.value);
                } else if (n.name === '#text') {
                    to.appendChild(doc.createTextNode(n.value));
                } else {
                    const el = doc.createElement(n.name);
                    if (n.classes.length) el.className = n.classes.join(' ');
                    if (n.name === 'v') el.setAttribute('voice', n.value);
                    if (n.name === 'lang') el.setAttribute('lang', n.value);
                    to.appendChild(el);
                    const entry = { el, before: times.length, after: 0 };
                    all.push(entry);
                    fill(el, n.children);
                    entry.after = times.length;
                }
            }
        };
        fill(root, M.vtt.cueNodes(cue.text).children);
        cue.tree = { version: cue.version, root, times, all };
        return cue.tree;
    }

    // Marks what is past and what is to come; answers when that next changes.
    function markTime(tree, now) {
        for (const { el, before, after } of tree.all) {
            const past = tree.times.slice(after).some((t) => t <= now);
            const future = tree.times.slice(0, before).some((t) => t > now);
            if (past) el.setAttribute('data-past', '');
            else el.removeAttribute('data-past');
            if (future) el.setAttribute('data-future', '');
            else el.removeAttribute('data-future');
        }
        let next = Infinity;
        for (const t of tree.times) if (t > now && t < next) next = t;
        return next;
    }

    // ---- styles ------------------------------------------------------------

    const NAMED_SIZES = {
        'xx-small': 9, 'x-small': 10, small: 13, medium: 16, large: 18, 'x-large': 24, 'xx-large': 32,
    };

    // A font size, of one inside `of`: {times, px}; null when it is none.
    function fontSize(text, of, element) {
        const s = text.toLowerCase();
        if (NAMED_SIZES[s]) return { times: 0, px: NAMED_SIZES[s] };
        const scaled = (k) => ({ times: of.times * k, px: of.px * k });
        if (s === 'smaller') return scaled(1 / 1.2);
        if (s === 'larger') return scaled(1.2);
        const m = /^(\d*\.?\d+)(px|em|rem|%|pt|vh|vw)$/.exec(s);
        if (!m) return null;
        const n = Number(m[1]);
        switch (m[2]) {
            case 'px': return { times: 0, px: n };
            case 'pt': return { times: 0, px: n * 4 / 3 };
            case 'rem': return { times: 0, px: n * 16 };
            case 'em': return scaled(n);
            case '%': return scaled(n / 100);
            case 'vh': return { times: n / 5, px: 0 };   // of the video, which a cue has 5 of
            default: return { times: 0, px: n * element.clientWidth / 100 };
        }
    }

    function fontWeight(text, of) {
        if (text === 'normal') return 400;
        if (text === 'bold') return 700;
        if (text === 'bolder') return of < 400 ? 400 : of < 600 ? 700 : 900;
        if (text === 'lighter') return of < 600 ? 100 : of < 800 ? 400 : 700;
        const n = Number(text);
        return n >= 1 && n <= 1000 ? n : of;
    }

    // The style inside `node`, whose parent has `of`.
    function styled(of, node, name, said, element) {
        const s = { ...of, back: '' };
        if (name === 'b') s.weight = 700;
        if (name === 'i') s.italic = true;
        if (name === 'u') s.underline = true;
        if (name === 'rt') s.size = { times: of.size.times / 2, px: of.size.px / 2 };
        if (said['font-size']) s.size = fontSize(said['font-size'], of.size, element) || s.size;
        if (said['font-family']) s.family = said['font-family'];
        if (said['font-weight']) s.weight = fontWeight(said['font-weight'], of.weight);
        if (said['font-style']) s.italic = said['font-style'] !== 'normal';
        if (said.color && said.color.toLowerCase() !== 'currentcolor') s.color = said.color;
        if (said.opacity) {
            const n = parseFloat(said.opacity) / (said.opacity.endsWith('%') ? 100 : 1);
            if (n >= 0) s.opacity = of.opacity * Math.min(1, n);
        }
        if (said.visibility) s.hidden = said.visibility !== 'visible';
        if (said['text-shadow']) s.shadow = said['text-shadow'] === 'none' ? '' : said['text-shadow'];
        if (said['background-color']) s.back = said['background-color'];
        const lines = said['text-decoration'];
        if (lines) {
            // An ancestor's lines go on through it.
            s.underline = of.underline || /\bunderline\b/.test(lines);
            s.through = of.through || /\bline-through\b/.test(lines);
            s.over = of.over || /\boverline\b/.test(lines);
        }
        if (said['line-height']) s.line = lineHeight(said['line-height'], of.line);
        if (said['white-space']) s.space = said['white-space'];
        return s;
    }

    // Times the font size and px; 0 and 0 for the font's own.
    function lineHeight(text, of) {
        if (text === 'normal') return { times: 0, px: 0 };
        const m = /^(\d*\.?\d+)(px|em|%|)$/.exec(text);
        if (!m) return of;
        const n = Number(m[1]);
        return m[2] === 'px' ? { times: 0, px: n } : { times: m[2] === '%' ? n / 100 : n, px: 0 };
    }

    // {times, px, color} of a cue's outline, which is drawn solid whatever its style; no thickness for none.
    const WIDTHS = { thin: 1, medium: 3, thick: 5 };
    function outlineOf(said, style, element) {
        const none = { times: 0, px: 0, color: '' };
        if (/^(?:none|hidden|)$/i.test(said['outline-style'] || '')) return none;
        const text = (said['outline-width'] || 'medium').toLowerCase();
        const width = WIDTHS[text] ? { times: 0, px: WIDTHS[text] } : text === '0' ? null : fontSize(text, style.size, element);
        if (!width) return none;
        const color = said['outline-color'] || '';
        return { times: width.times, px: width.px, color: /^(?:|currentcolor|auto|invert)$/i.test(color) ? style.color : color };
    }

    const PLAIN = {
        size: { times: 1, px: 0 }, family: 'sans-serif', weight: 400, italic: false, color: 'rgba(255, 255, 255, 1)',
        opacity: 1, hidden: false, underline: false, through: false, over: false, shadow: '', back: '',
        line: { times: 0, px: 0 }, space: 'pre-line',
    };
    const BACK = 'rgba(0, 0, 0, 0.8)';

    // ---- telling the element -----------------------------------------------

    const REGION_NONE = -1;
    let segments = 0;   // of ruby, in a cue

    function tellRuns(node, style, rules, value, element, inRuby) {
        for (let n = node.firstChild; n; n = n.nextSibling) {
            if (n.nodeType === 3) {
                const s = style;
                M.cueRun(n.data, inRuby > 0 ? segments : inRuby, s.size.times, s.size.px, s.family, s.weight, s.italic, s.color, s.opacity,
                    s.hidden, s.underline, s.through, s.over, s.shadow, s.back);
                continue;
            }
            if (n.nodeType !== 1) continue;
            const name = n.localName;
            const inside = styled(style, n, name, cascade(rules, n, false, false, value), element);
            if (!inside.back) inside.back = style.back;
            if (name === 'ruby') {
                segments++;
                tellRuns(n, inside, rules, value, element, segments);
                segments++;
            } else if (name === 'rt') {
                tellRuns(n, inside, rules, value, element, -segments);
                segments++;
            } else {
                tellRuns(n, inside, rules, value, element, inRuby > 0 ? segments : inRuby);
            }
        }
    }

    function tellCue(element, shown, rules, region, value, now) {
        const { cue: c, before } = shown;
        const tree = treeOf(c);
        const next = markTime(tree, now);
        const said = cascade(rules, tree.root, false, true, value);
        const style = styled(PLAIN, tree.root, '', said, element);
        const back = style.back || BACK;
        style.back = '';
        M.cueAdd(c.serial, region, c.vertical, c.snapToLines, c.line === 'auto' ? NaN : c.line, c.lineAlign,
            c.position === 'auto' ? NaN : c.position, c.positionAlign, c.size, c.align, before, back,
            style.line.times, style.line.px, !/nowrap|^pre$/.test(style.space) && !/nowrap/.test(said['text-wrap-mode'] || said['text-wrap'] || ''), /^pre$|pre-wrap|break-spaces/.test(style.space));
        const outline = outlineOf(said, style, element);
        M.cueBox(!/\b(?:wrap|stable|pretty|auto|nowrap)\b/.test(said['text-wrap-style'] || said['text-wrap'] || ''),
            outline.times, outline.px, outline.color);
        // An empty text has a line's height too: the first run says of which font.
        M.cueRun('', 0, style.size.times, style.size.px, style.family, style.weight, style.italic, style.color,
            style.opacity, style.hidden, false, false, false, '', '');
        segments = 0;
        tellRuns(tree.root, style, rules, value, element, 0);
        return next;
    }

    // Has `element` show the cues of `some`; answers the time it looks different at.
    M.showCues = (element, some, now) => {
        let next = Infinity;
        M.cuesBegin();
        if (some.length) {
            const page = pageRules(element);
            let computed = null;
            const value = (text) => (text.includes('var(') ? text.replace(/var\(\s*(--[\w-]+)\s*(?:,([^()]*))?\)/g, (all, name, other) => {
                computed = computed || g.getComputedStyle(element);
                return computed.getPropertyValue(name).trim() || (other || '').trim();
            }) : text);
            const numbers = new Map();   // region -> its number
            for (const shown of some) {
                const rules = trackRules(shown.track).concat(page);
                const r = shown.cue.region;
                let region = REGION_NONE;
                if (r) {
                    if (!numbers.has(r)) {
                        const as = g.document.createElement('cue-region');
                        if (r.id) as.id = r.id;
                        const said = cascade(rules, as, true, true, value);
                        M.cueRegion(r.width, r.lines, r.regionAnchor[0], r.regionAnchor[1], r.viewportAnchor[0],
                            r.viewportAnchor[1], r.scroll === 'up', said['background-color'] || BACK);
                        numbers.set(r, numbers.size);
                    }
                    region = numbers.get(r);
                }
                next = Math.min(next, tellCue(element, shown, rules, region, value, now));
            }
        }
        M.cuesEnd(element);
        return next;
    };
})();
