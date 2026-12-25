// WebVTT and SubRip, read (docs/text-track-api.js): a file into cues, regions
// and style sheets, and a cue's text into a tree of nodes, the way the WebVTT
// specification's parser does. js/text_tracks.js makes the objects a page sees
// of them.
//
//   M.vtt.parse(text)      {cues, regions, styles}, or null for a file that is not WebVTT
//   M.vtt.parseSrt(text)   the same of a SubRip file, its text made WebVTT's
//   M.vtt.isSrt(text)      whether it reads as one
//   M.vtt.cueNodes(text)   the root of a cue text's nodes
//   M.vtt.fragment(root)   those as a DocumentFragment (VTTCue.getCueAsHTML)
//
// A node is {name, classes, value, children}: `name` is '' for the root, 'c',
// 'i', 'b', 'u', 'ruby', 'rt', 'v' and 'lang' (`value`: the voice, the
// language), '#text' and '#time' (`value`: the text, the seconds).
(function () {
    'use strict';

    const g = globalThis;
    const M = g.__bro_media;

    const isSpace = (c) => c === ' ' || c === '\t' || c === '\n' || c === '\f' || c === '\r';
    const isDigit = (c) => c >= '0' && c <= '9';

    // ---- times and numbers -------------------------------------------------

    // A timestamp at s[at]: {time, end}, or null.
    function timestamp(s, at) {
        const digits = () => {
            const from = at;
            while (at < s.length && isDigit(s[at])) at++;
            return s.slice(from, at);
        };
        const first = digits();
        if (!first) return null;
        let hours = first.length !== 2 || Number(first) > 59;
        if (s[at++] !== ':') return null;
        const second = digits();
        if (second.length !== 2) return null;
        let h = 0, m = Number(first), sec = Number(second);
        if (hours || s[at] === ':') {
            if (s[at++] !== ':') return null;
            const third = digits();
            if (third.length !== 2) return null;
            h = Number(first);
            m = Number(second);
            sec = Number(third);
        }
        if (s[at++] !== '.') return null;
        const ms = digits();
        if (ms.length !== 3 || m > 59 || sec > 59) return null;
        return { time: h * 3600 + m * 60 + sec + Number(ms) / 1000, end: at };
    }

    // "0" to "100", with a % sign; null for anything else.
    function percentage(s) {
        if (!/^\d+(\.\d+)?%$/.test(s)) return null;
        const n = parseFloat(s);
        return n <= 100 ? n : null;
    }

    const words = (s) => s.split(/[ \t\n\f\r]+/).filter((w) => w);

    // `name:value` words, the ones that have both.
    function eachSetting(s, tell) {
        for (const word of words(s)) {
            const colon = word.indexOf(':');
            if (colon > 0 && colon < word.length - 1) tell(word.slice(0, colon), word.slice(colon + 1));
        }
    }

    // ---- a region's block --------------------------------------------------

    function anchor(value) {
        const comma = value.indexOf(',');
        if (comma < 0) return null;
        const x = percentage(value.slice(0, comma)), y = percentage(value.slice(comma + 1));
        return x === null || y === null ? null : [x, y];
    }

    function parseRegion(text) {
        const r = { id: '', width: 100, lines: 3, regionAnchor: [0, 100], viewportAnchor: [0, 100], scroll: '' };
        eachSetting(text, (name, value) => {
            if (name === 'id') r.id = value;
            else if (name === 'width') r.width = percentage(value) ?? r.width;
            else if (name === 'lines') r.lines = /^\d+$/.test(value) ? Number(value) : r.lines;
            else if (name === 'regionanchor') r.regionAnchor = anchor(value) || r.regionAnchor;
            else if (name === 'viewportanchor') r.viewportAnchor = anchor(value) || r.viewportAnchor;
            else if (name === 'scroll' && value === 'up') r.scroll = 'up';
        });
        return r;
    }

    // ---- a cue's first line ------------------------------------------------

    const LINE_ALIGNS = ['start', 'center', 'end'];
    const POSITION_ALIGNS = ['line-left', 'center', 'line-right'];
    const ALIGNS = ['start', 'center', 'end', 'left', 'right'];

    function newCue() {
        return {
            id: '', start: 0, end: 0, text: '', region: null, vertical: '', snapToLines: true, line: 'auto',
            lineAlign: 'start', position: 'auto', positionAlign: 'auto', size: 100, align: 'center', pauseOnExit: false,
        };
    }

    // `a,b`: the two, the second null when there is no comma.
    function pair(value) {
        const comma = value.indexOf(',');
        return comma < 0 ? [value, null] : [value.slice(0, comma), value.slice(comma + 1)];
    }

    function parseSettings(cue, s, regions) {
        eachSetting(s, (name, value) => {
            if (name === 'region') {
                cue.region = null;
                for (const r of regions) if (r.id === value) cue.region = r;
            } else if (name === 'vertical') {
                if (value === 'rl' || value === 'lr') cue.vertical = value;
            } else if (name === 'line') {
                const [at, align] = pair(value);
                if (align !== null && !LINE_ALIGNS.includes(align)) return;
                let line;
                if (at.endsWith('%')) line = percentage(at);
                else line = /^-?\d+(\.\d+)?$/.test(at) ? parseFloat(at) : null;
                if (line === null) return;
                cue.line = line;
                cue.snapToLines = !at.endsWith('%');
                if (align !== null) cue.lineAlign = align;
            } else if (name === 'position') {
                const [at, align] = pair(value);
                if (align !== null && !POSITION_ALIGNS.includes(align)) return;
                const position = percentage(at);
                if (position === null) return;
                cue.position = position;
                if (align !== null) cue.positionAlign = align;
            } else if (name === 'size') {
                cue.size = percentage(value) ?? cue.size;
            } else if (name === 'align') {
                if (ALIGNS.includes(value)) cue.align = value;
            }
        });
        if (cue.region && (cue.line !== 'auto' || cue.size !== 100 || cue.vertical)) cue.region = null;
    }

    // The times and settings of a line with an arrow; false when there are none.
    function parseTimings(cue, line, regions) {
        let at = 0;
        const skip = () => { while (at < line.length && isSpace(line[at])) at++; };
        skip();
        const start = timestamp(line, at);
        if (!start) return false;
        at = start.end;
        skip();
        if (line.slice(at, at + 3) !== '-->') return false;
        at += 3;
        skip();
        const end = timestamp(line, at);
        if (!end) return false;
        cue.start = start.time;
        cue.end = end.time;
        parseSettings(cue, line.slice(end.end), regions);
        return true;
    }

    // ---- the file ----------------------------------------------------------

    const normal = (text) => String(text).replace(/^\uFEFF/, '').replace(/\0/g, '\uFFFD').replace(/\r\n?/g, '\n');

    function parse(source) {
        const text = normal(source);
        if (!/^WEBVTT(?:[ \t\n]|$)/.test(text)) return null;
        const out = { cues: [], regions: [], styles: [] };
        let at = text.indexOf('\n');
        if (at < 0) return out;
        at++;
        let seenCue = false;

        function block(inHeader) {
            let count = 0, buffer = '', arrow = false, cue = null, kind = '';
            for (;;) {
                const from = at;
                let end = text.indexOf('\n', at);
                const last = end < 0;
                if (last) end = text.length;
                const line = text.slice(at, end);
                at = last ? end : end + 1;
                count++;
                if (line.includes('-->')) {
                    if (inHeader || !(count === 1 || (count === 2 && !arrow))) {
                        at = from;   // the next block's
                        break;
                    }
                    arrow = true;
                    const made = newCue();
                    made.id = buffer;
                    if (parseTimings(made, line, out.regions)) {
                        cue = made;
                        buffer = '';
                        seenCue = true;
                    }
                } else if (!line) {
                    break;
                } else {
                    if (!inHeader && count === 2 && !seenCue && !cue) {
                        if (/^STYLE[ \t\f]*$/.test(buffer)) kind = 'style';
                        else if (/^REGION[ \t\f]*$/.test(buffer)) kind = 'region';
                        if (kind) buffer = '';
                    }
                    buffer += (buffer ? '\n' : '') + line;
                }
                if (last) break;
            }
            if (cue) {
                cue.text = buffer;
                out.cues.push(cue);
            } else if (kind === 'style') {
                out.styles.push(buffer);
            } else if (kind === 'region') {
                out.regions.push(parseRegion(buffer));
            }
        }

        const blanks = () => { while (text[at] === '\n') at++; };
        if (at < text.length && text[at] !== '\n') block(true);
        blanks();
        while (at < text.length) {
            block(false);
            blanks();
        }
        return out;
    }

    // ---- SubRip ------------------------------------------------------------

    const SRT_TIME = /^\s*(?:(\d+):)?(\d{1,2}):(\d{1,2})[,.](\d{1,3})\s*-->\s*(?:(\d+):)?(\d{1,2}):(\d{1,2})[,.](\d{1,3})/;
    const SRT_START = /^\s*(?:\d+[ \t]*\n)?[ \t]*(?:\d+:)?\d{1,2}:\d{1,2},\d{1,3}[ \t]*-->/;

    const srtSeconds = (m, i) => Number(m[i] || 0) * 3600 + Number(m[i + 1]) * 60 + Number(m[i + 2]) +
        Number(m[i + 3].padEnd(3, '0')) / 1000;

    // {\an1} to {\an9}, a phone's keypad: where the cue is and how it is aligned.
    function srtPlace(cue, n) {
        const column = (n - 1) % 3, row = Math.floor((n - 1) / 3);
        cue.align = ['left', 'center', 'right'][column];
        if (row === 2) cue.line = 0;
        if (row === 1) {
            cue.snapToLines = false;
            cue.line = 50;
            cue.lineAlign = 'center';
        }
    }

    // <i>, <b> and <u> are WebVTT's too; a <font>'s colour becomes a class with
    // a style of its own; any other tag goes, and its text stays.
    function srtText(cue, text, colours) {
        const fonts = [];
        return text.replace(/\{\\([^}]*)\}/g, (all, code) => {
            const place = /^an?([1-9])$/.exec(code);
            if (place) srtPlace(cue, Number(place[1]));
            return '';
        }).replace(/&(?!#?\w+;)/g, '&amp;').replace(/<([^<>\n]*)>|<|>/g, (all, tag) => {
            if (all === '<') return '&lt;';
            if (all === '>') return '&gt;';
            const m = /^\s*(\/?)\s*([a-zA-Z]+)([^]*)$/.exec(tag);
            if (!m) return /^[\s\d]/.test(tag) || !tag ? '&lt;' + tag + '&gt;' : '';
            const name = m[2].toLowerCase();
            if (name === 'i' || name === 'b' || name === 'u') return '<' + m[1] + name + '>';
            if (name !== 'font') return '';
            if (m[1]) return fonts.pop() ? '</c>' : '';
            const colour = /color\s*=\s*["']?\s*(#?[0-9a-zA-Z]+)/i.exec(m[3]);
            fonts.push(!!colour);
            if (!colour) return '';
            let css = colour[1].toLowerCase();
            if (/^[0-9a-f]{6}$/.test(css)) css = '#' + css;
            const known = 'srt-' + css.replace('#', '');
            colours.set(known, css);
            return '<c.' + known + '>';
        });
    }

    function parseSrt(source) {
        const lines = normal(source).split('\n');
        const out = { cues: [], regions: [], styles: [] };
        const colours = new Map();
        let i = 0;
        while (i < lines.length) {
            const m = SRT_TIME.exec(lines[i]);
            if (!m) {
                i++;
                continue;
            }
            const cue = newCue();
            const before = i > 0 ? lines[i - 1].trim() : '';
            if (/^\d+$/.test(before)) cue.id = before;
            cue.start = srtSeconds(m, 1);
            cue.end = srtSeconds(m, 5);
            i++;
            const text = [];
            // A blank line ends it, but where the text goes on after one, it goes on.
            while (i < lines.length && !SRT_TIME.test(lines[i]) &&
                   !(/^\s*\d+\s*$/.test(lines[i]) && i + 1 < lines.length && SRT_TIME.test(lines[i + 1]))) {
                text.push(lines[i++]);
            }
            cue.text = srtText(cue, text.join('\n').trim().replace(/\n{2,}/g, '\n'), colours);
            out.cues.push(cue);
        }
        for (const [name, css] of colours) out.styles.push('::cue(.' + name + ') { color: ' + css + ' }');
        return out;
    }

    // ---- a cue's text ------------------------------------------------------

    // A character reference is what HTML says it is.
    const references = new Map();
    let decoder = null;
    function reference(s, at) {
        const m = /^&(?:#[0-9]+;?|#[xX][0-9a-fA-F]+;?|[a-zA-Z][a-zA-Z0-9]*;?)/.exec(s.slice(at, at + 40));
        if (!m) return { text: '&', end: at + 1 };
        let text = references.get(m[0]);
        if (text === undefined) {
            if (!decoder) decoder = g.document.createElement('div');
            decoder.innerHTML = m[0];
            text = decoder.textContent;
            references.set(m[0], text);
        }
        return { text, end: at + m[0].length };
    }

    const SPANS = ['c', 'i', 'b', 'u', 'ruby', 'rt', 'v', 'lang'];
    const node = (name, value, classes) => ({ name, value: value || '', classes: classes || [], children: [] });

    function cueNodes(source) {
        const s = String(source).replace(/\r\n?/g, '\n');
        const root = node('');
        const open = [root];
        const current = () => open[open.length - 1];
        let at = 0;

        function tag() {
            at++;   // the '<'
            if (s[at] === '/') {
                let name = '';
                for (at++; at < s.length && s[at] !== '>'; at++) name += s[at];
                at++;
                const last = current().name;
                if (last && last === name) open.pop();
                else if (name === 'ruby' && last === 'rt') open.length -= 2;
                return;
            }
            if (isDigit(s[at])) {
                let text = '';
                for (; at < s.length && s[at] !== '>'; at++) text += s[at];
                at++;
                const t = timestamp(text, 0);
                if (t && t.end === text.length) current().children.push(node('#time', t.time));
                return;
            }
            let name = '';
            while (at < s.length && s[at] !== '>' && s[at] !== '.' && !isSpace(s[at])) name += s[at++];
            const classes = [];
            while (s[at] === '.') {
                let one = '';
                for (at++; at < s.length && s[at] !== '>' && s[at] !== '.' && !isSpace(s[at]); at++) one += s[at];
                if (one) classes.push(one);
            }
            let annotation = '';
            while (at < s.length && s[at] !== '>') {
                if (s[at] === '&') {
                    const r = reference(s, at);
                    annotation += r.text;
                    at = r.end;
                } else {
                    annotation += s[at++];
                }
            }
            at++;
            if (!SPANS.includes(name) || (name === 'rt' && current().name !== 'ruby')) return;
            const value = name === 'v' || name === 'lang' ? words(annotation).join(' ') : '';
            const made = node(name, value, classes);
            current().children.push(made);
            open.push(made);
        }

        while (at < s.length) {
            if (s[at] === '<') {
                tag();
                continue;
            }
            let text = '';
            while (at < s.length && s[at] !== '<') {
                if (s[at] === '&') {
                    const r = reference(s, at);
                    text += r.text;
                    at = r.end;
                } else {
                    text += s[at++];
                }
            }
            if (text) current().children.push(node('#text', text));
        }
        return root;
    }

    const HTML_NAMES = { c: 'span', v: 'span', lang: 'span' };

    function clock(seconds) {
        const ms = Math.round(seconds * 1000);
        const two = (n) => String(n).padStart(2, '0');
        return two(Math.floor(ms / 3600000)) + ':' + two(Math.floor(ms / 60000) % 60) + ':' +
            two(Math.floor(ms / 1000) % 60) + '.' + String(ms % 1000).padStart(3, '0');
    }

    function fragment(root) {
        const doc = g.document;
        const fill = (to, nodes) => {
            for (const n of nodes) {
                if (n.name === '#text') {
                    to.appendChild(doc.createTextNode(n.value));
                } else if (n.name === '#time') {
                    if (typeof doc.createProcessingInstruction === 'function') {
                        to.appendChild(doc.createProcessingInstruction('timestamp', clock(n.value)));
                    }
                } else {
                    const el = doc.createElement(HTML_NAMES[n.name] || n.name);
                    if (n.name === 'v') el.setAttribute('title', n.value);
                    if (n.name === 'lang') el.setAttribute('lang', n.value);
                    if (n.classes.length) el.className = n.classes.join(' ');
                    fill(el, n.children);
                    to.appendChild(el);
                }
            }
            return to;
        };
        return fill(doc.createDocumentFragment(), root.children);
    }

    M.vtt = { parse, parseSrt, isSrt: (text) => SRT_START.test(normal(text)), cueNodes, fragment };
})();
