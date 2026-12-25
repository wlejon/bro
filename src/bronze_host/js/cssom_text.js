// What the CSSOM's rules read out of the preludes of at-rules, and how they are
// written back: `__bro_cssom.text`, for js/cssom_style.js and js/cssom_rules.js.
//
// Each reader takes a prelude without its at-keyword and comments, and answers
// null for one the grammar does not allow.
(function () {
    'use strict';

    const collapse = (s) => s.replace(/\s+/g, ' ').trim();
    const nameText = (name) => globalThis.CSS.escape(name);

    // --- Names, strings and urls ---------------------------------------------

    function string(s) {
        let out = '"';
        for (const c of String(s)) {
            const code = c.codePointAt(0);
            if (code === 0) out += '\ufffd';
            else if (code < 0x20 || code === 0x7f) out += '\\' + code.toString(16) + ' ';
            else out += (c === '"' || c === '\\' ? '\\' : '') + c;
        }
        return out + '"';
    }

    const url = (s) => 'url(' + string(s) + ')';

    // A backslash at i: [what it stands for, the index past it].
    function escapeAt(text, i) {
        const hex = /^[0-9a-f]{1,6}/i.exec(text.slice(i + 1, i + 7));
        if (!hex) return [text[i + 1] || '', i + 2];
        let end = i + 1 + hex[0].length;
        if (text[end] === '\r' && text[end + 1] === '\n') end += 2;
        else if (/\s/.test(text[end] || '')) end++;
        const code = parseInt(hex[0], 16);
        const bad = code === 0 || code > 0x10ffff || (code >= 0xd800 && code <= 0xdfff);
        return [bad ? '\ufffd' : String.fromCodePoint(code), end];
    }

    // The identifier at i: [name, the index past it], or null.
    function identAt(text, i) {
        let name = '';
        let j = i;
        while (j < text.length) {
            if (text[j] === '\\') {
                if (j + 1 >= text.length || text[j + 1] === '\n') break;
                const e = escapeAt(text, j);
                name += e[0];
                j = e[1];
            } else if (/[-\w]/.test(text[j]) || text[j] > '\x7f') {
                name += text[j++];
            } else {
                break;
            }
        }
        if (j === i || /^(-?\d|-$)/.test(text.slice(i, j))) return null;
        return [name, j];
    }

    // The string at i: [value, the index past it], or null.
    function stringAt(text, i) {
        const quote = text[i];
        if (quote !== '"' && quote !== "'") return null;
        let value = '';
        let j = i + 1;
        while (j < text.length && text[j] !== quote) {
            if (text[j] === '\\' && text[j + 1] === '\n') {
                j += 2;
            } else if (text[j] === '\\') {
                const e = escapeAt(text, j);
                value += e[0];
                j = e[1];
            } else {
                value += text[j++];
            }
        }
        return [value, Math.min(j + 1, text.length)];
    }

    // A string or url() at i: [value, the index past it], or null.
    function addressAt(text, i) {
        const quoted = stringAt(text, i);
        if (quoted) return quoted;
        const open = /^url\(\s*/i.exec(text.slice(i));
        if (!open) return null;
        let j = i + open[0].length;
        const inner = stringAt(text, j);
        if (inner) {
            j = inner[1];
            while (/\s/.test(text[j] || '')) j++;
            return j < text.length && text[j] !== ')' ? null : [inner[0], Math.min(j + 1, text.length)];
        }
        let value = '';
        while (j < text.length && text[j] !== ')') {
            if (text[j] === '\\') {
                const e = escapeAt(text, j);
                value += e[0];
                j = e[1];
            } else {
                value += text[j++];
            }
        }
        value = value.trim();
        return /[\s"'(]/.test(value) ? null : [value, Math.min(j + 1, text.length)];
    }

    // The index past the ')' closing the '(' at i.
    function closing(text, i) {
        let depth = 0;
        while (i < text.length) {
            const c = text[i];
            if (c === '\\') { i += 2; continue; }
            if (c === '"' || c === "'") { i = stringAt(text, i)[1]; continue; }
            if (c === '(') depth++;
            else if (c === ')' && --depth === 0) return i + 1;
            i++;
        }
        return text.length;
    }

    // --- @namespace ------------------------------------------------------------

    // `[prefix] <string or url>`.
    function namespace(prelude) {
        const text = prelude.trim();
        let i = 0;
        let prefix = '';
        if (!addressAt(text, 0)) {
            const name = identAt(text, 0);
            if (!name) return null;
            prefix = name[0];
            i = name[1];
            while (/\s/.test(text[i] || '')) i++;
        }
        const uri = addressAt(text, i);
        return uri && text.slice(uri[1]).trim() === '' ? { prefix: prefix, uri: uri[0] } : null;
    }

    // --- @import ---------------------------------------------------------------

    // The name in `layer(...)`: idents joined by dots, or null.
    function layerName(text) {
        text = text.trim();
        const parts = [];
        for (let i = 0; ; i++) {
            const name = identAt(text, i);
            if (!name) return null;
            parts.push(name[0]);
            i = name[1];
            if (i >= text.length) return parts.join('.');
            if (text[i] !== '.') return null;
        }
    }

    // `<string or url> [layer | layer(name)] [supports(...)] [media]`. `layer`
    // and `supports` are null where there is none.
    function importRule(prelude) {
        const text = prelude.trim();
        const href = addressAt(text, 0);
        if (!href) return null;
        const out = { href: href[0], layer: null, supports: null, media: '' };
        let rest = text.slice(href[1]).trim();
        let bad = false;
        if (/^layer\(/i.test(rest)) {
            const end = closing(rest, 5);
            const name = layerName(rest.slice(6, end - 1));
            if (name === null) {
                bad = true;
            } else {
                out.layer = name;
                rest = rest.slice(end).trim();
            }
        } else if (/^layer(?![-\w\\(])/i.test(rest)) {
            out.layer = '';
            rest = rest.slice(5).trim();
        }
        if (!bad && /^supports\(/i.test(rest)) {
            const end = closing(rest, 8);
            out.supports = collapse(rest.slice(9, end - 1));
            rest = rest.slice(end).trim();
        }
        // A layer() that names none is read as the first of the media queries,
        // and as one is never true.
        out.media = bad ? ['not all'].concat(splitCommas(rest).slice(1).map(collapse)).join(', ') : collapse(rest);
        return out;
    }

    function importText(rule, media) {
        let out = '@import ' + url(rule.href);
        if (rule.layer !== null) out += rule.layer === '' ? ' layer' : ' layer(' + rule.layer + ')';
        if (rule.supports !== null) out += ' supports(' + rule.supports + ')';
        return out + (media ? ' ' + media : '') + ';';
    }

    // The parts between the commas outside brackets and strings.
    function splitCommas(text) {
        const out = [];
        let start = 0;
        let i = 0;
        while (i < text.length) {
            const c = text[i];
            if (c === '\\') { i += 2; continue; }
            if (c === '"' || c === "'") { i = stringAt(text, i)[1]; continue; }
            if (c === '(') { i = closing(text, i); continue; }
            if (c === ',') { out.push(text.slice(start, i)); start = i + 1; }
            i++;
        }
        out.push(text.slice(start));
        return out;
    }

    // --- @keyframes ------------------------------------------------------------

    // Keyframe selectors: `from`, `to` and percentages from 0 to 100, some
    // after the name of a timeline range.
    const ranges = /^(cover|contain|entry|exit|entry-crossing|exit-crossing|scroll)\s+/i;
    function keyframeSelector(text) {
        const out = [];
        for (const raw of String(text).split(',')) {
            let part = raw.trim().toLowerCase();
            const range = ranges.exec(part);
            if (range) part = part.slice(range[0].length);
            else if (part === 'from') part = '0%';
            else if (part === 'to') part = '100%';
            const m = /^([-+]?(?:\d+(?:\.\d+)?|\.\d+)(?:e[-+]?\d+)?)%$/.exec(part);
            const value = m ? Number(m[1]) : NaN;
            if (!m || (!range && (value < 0 || value > 100))) return null;
            out.push((range ? range[1] + ' ' : '') + String(value === 0 ? 0 : value) + '%');
        }
        return out.join(', ');
    }

    // The name of an @keyframes, an identifier or a string.
    function keyframesName(prelude) {
        const text = prelude.trim();
        const read = stringAt(text, 0) || identAt(text, 0);
        return read && read[1] >= text.length ? read[0] : null;
    }

    // A name that would be read as a keyword is written as a string.
    function keyframesNameText(name) {
        return /^(none|default|initial|inherit|unset|revert|revert-layer|)$/i.test(name) ? string(name) : nameText(name);
    }

    // --- @page -----------------------------------------------------------------

    // `name:pseudo...`, several between commas; '' for every page.
    function pageSelector(text) {
        text = String(text).trim();
        if (text === '') return '';
        const out = [];
        for (const raw of text.split(',')) {
            const part = raw.trim();
            const name = identAt(part, 0);
            const rest = name ? part.slice(name[1]) : part;
            if (part === '' || !/^(:(first|left|right|blank))*$/i.test(rest)) return null;
            if (name && name[0].toLowerCase() === 'auto') return null;
            out.push((name ? nameText(name[0]) : '') + rest.toLowerCase());
        }
        return out.join(', ');
    }

    __bro_cssom.text = {
        string: string, url: url, namespace: namespace, importRule: importRule, importText: importText,
        keyframeSelector: keyframeSelector, keyframesName: keyframesName, keyframesNameText: keyframesNameText,
        pageSelector: pageSelector, layerName: layerName, splitCommas: splitCommas, closing: closing, identAt: identAt,
        stringAt: stringAt, collapse: collapse, nameText: nameText,
    };
})();
