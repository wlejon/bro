// bro.svg.serialize (docs/svg-api.js): an <svg> of a page as the text of a file.
//
// What a page's sheets give each element is written on it as presentation
// attributes, which every program that reads SVG knows, or in its `style` where
// SVG has no attribute for it. What it refers to elsewhere in the page (an icon
// sheet's symbols, another <svg>'s gradients) comes along in a <defs>.
(function () {
    'use strict';

    const g = globalThis;
    const SVG = 'http://www.w3.org/2000/svg';
    const XLINK = 'http://www.w3.org/1999/xlink';

    // Property and initial value, as valueOf() below writes them.
    const INHERITED = {
        color: '#000000', fill: '#000000', 'fill-opacity': '1', 'fill-rule': 'nonzero', stroke: 'none', 'stroke-opacity': '1',
        'stroke-width': '1', 'stroke-linecap': 'butt', 'stroke-linejoin': 'miter', 'stroke-miterlimit': '4',
        'stroke-dasharray': 'none', 'stroke-dashoffset': '0', 'clip-rule': 'nonzero', 'marker-start': 'none', 'marker-mid': 'none',
        'marker-end': 'none', 'paint-order': 'normal', visibility: 'visible', 'color-interpolation-filters': 'linearrgb',
        'shape-rendering': 'auto', 'text-rendering': 'auto', 'image-rendering': 'auto', 'pointer-events': 'auto',
        'text-anchor': 'start', 'dominant-baseline': 'auto', direction: 'ltr', 'writing-mode': 'horizontal-tb',
        'letter-spacing': 'normal', 'word-spacing': 'normal', 'font-family': '', 'font-size': '', 'font-style': 'normal',
        'font-weight': '400', 'font-stretch': '100%', 'font-variant': 'normal', 'white-space': 'normal',
    };
    const OWN = {
        opacity: '1', display: 'inline', 'clip-path': 'none', filter: 'none', 'vector-effect': 'none', 'alignment-baseline': 'auto',
        'baseline-shift': 'baseline', 'mix-blend-mode': 'normal', isolation: 'auto', 'mask-type': 'luminance',
    };
    // Those only some elements have a use for.
    const ONLY = {
        stop: { 'stop-color': '#000000', 'stop-opacity': '1' },
        feFlood: { 'flood-color': '#000000', 'flood-opacity': '1' },
        feDropShadow: { 'flood-color': '#000000', 'flood-opacity': '1' },
        feDiffuseLighting: { 'lighting-color': '#ffffff' },
        feSpecularLighting: { 'lighting-color': '#ffffff' },
    };
    const OPACITY_OF = { fill: 'fill-opacity', stroke: 'stroke-opacity', 'stop-color': 'stop-opacity', 'flood-color': 'flood-opacity' };
    // SVG has no attribute for these.
    const STYLE_ONLY = new Set(['mix-blend-mode', 'isolation', 'white-space']);
    const GEOMETRY = {
        rect: ['x', 'y', 'width', 'height', 'rx', 'ry'], image: ['x', 'y', 'width', 'height'], use: ['x', 'y', 'width', 'height'],
        foreignObject: ['x', 'y', 'width', 'height'], svg: ['x', 'y', 'width', 'height'], circle: ['cx', 'cy', 'r'],
        ellipse: ['cx', 'cy', 'rx', 'ry'],
    };
    const UNDRAWN = new Set(['title', 'desc', 'metadata']);
    const ANIMATIONS = new Set(['animate', 'set', 'animateTransform', 'animateMotion']);
    // What these hold inherits from where they stand, not from who uses them.
    const STANDING = new Set(['linearGradient', 'radialGradient', 'pattern', 'clipPath', 'mask', 'marker', 'filter']);
    // Those whose href older programs read as xlink:href.
    const LINKS = new Set(['use', 'image', 'textPath', 'linearGradient', 'radialGradient', 'pattern', 'mpath', 'animate',
        'animateTransform', 'animateMotion', 'set', 'feImage', 'filter']);

    const text = (n) => String(Number((+n).toPrecision(6)));
    const REFERENCE = /url\(\s*["']?[^"')]*#([^"')]+)["']?\s*\)/g;

    // [#rrggbb, alpha] of rgb() and rgba(); null for any other text.
    function colour(value) {
        const m = /^rgba?\(([^()]*)\)$/i.exec(value);
        if (!m) return null;
        const parts = m[1].split(/[\s,/]+/).filter(Boolean);
        if (parts.length < 3) return null;
        const part = (s, of) => (s.endsWith('%') ? parseFloat(s) / 100 * of : parseFloat(s));
        const hex = parts.slice(0, 3).map((s) => Math.max(0, Math.min(255, Math.round(part(s, 255)))).toString(16).padStart(2, '0'));
        return ['#' + hex.join(''), parts.length > 3 ? part(parts[3], 1) : 1];
    }
    const NAMED = { black: '#000000', white: '#ffffff', transparent: 'none', bold: '700' };

    function valueOf(raw) {
        let v = raw.trim().replace(REFERENCE, 'url(#$1)');
        const low = v.toLowerCase();
        if (Object.hasOwn(NAMED, low)) return NAMED[low];
        if (low === 'linearrgb' || low === 'srgb') return low;
        if (/^[-+\d.e]+px$/i.test(v)) v = text(parseFloat(v));
        return v;
    }

    // What `cs` says of the properties `names`, opacity parted from colour.
    function valuesOf(cs, names) {
        const out = {};
        for (const name of names) {
            const v = valueOf(cs.getPropertyValue(name));
            if (v !== '') out[name] = v;
        }
        for (const name of Object.keys(OPACITY_OF)) {
            const c = out[name] && colour(out[name]);
            if (!c) continue;
            out[name] = c[0];
            const o = out[OPACITY_OF[name]] || '1';
            const own = o.endsWith('%') ? parseFloat(o) / 100 : parseFloat(o);
            out[OPACITY_OF[name]] = text(own * c[1]);
        }
        for (const name of ['color', 'lighting-color']) {
            const c = out[name] && colour(out[name]);
            if (c) out[name] = c[0];
        }
        return out;
    }

    // --- One element -----------------------------------------------------------

    // The matrix from el's user space to its parent's.
    function placeOf(el) {
        const ctm = g.__bro_geometry.svgCTM;
        const a = ctm(el.parentNode, false), b = ctm(el, false);
        if (!a || !b) return null;
        const det = a[0] * a[3] - a[1] * a[2];
        if (!(Math.abs(det) > 1e-12)) return null;
        const i = [a[3] / det, -a[1] / det, -a[2] / det, a[0] / det];
        const x = b[4] - a[4], y = b[5] - a[5];
        return [i[0] * b[0] + i[2] * b[1], i[1] * b[0] + i[3] * b[1], i[0] * b[2] + i[2] * b[3], i[1] * b[2] + i[3] * b[3],
            i[0] * x + i[2] * y, i[1] * x + i[3] * y];
    }

    class Writer {
        constructor(root) {
            this.document = root.ownerDocument;
            this.window = this.document.defaultView || g;
            // What SMIL animates of each element: it keeps its attribute.
            this.animated = new Map();
            // The <text>s written, as they are in the page.
            this.texts = [];
        }

        noteAnimations(el) {
            for (const a of el.querySelectorAll('*')) {
                const target = ANIMATIONS.has(a.localName) && a.targetElement;
                if (!target) continue;
                if (!this.animated.has(target)) this.animated.set(target, new Set());
                const names = this.animated.get(target);
                names.add(a.localName === 'animateMotion' ? 'transform' : a.getAttribute('attributeName'));
            }
        }

        // The page's styles of `from` and what is in it, written on its copy;
        // `above` has what the copy inherits.
        dress(from, to, above) {
            const name = from.localName;
            if (name === 'text') this.texts.push(from);
            const cs = this.window.getComputedStyle(from);
            const names = Object.keys(INHERITED);
            const own = { ...OWN, ...ONLY[name] };
            const values = valuesOf(cs, names.concat(Object.keys(own)));
            const kept = this.animated.get(from) || new Set();
            const style = [];

            const put = (property, value) => {
                if (STYLE_ONLY.has(property) || (/^(?:filter|clip-path)$/.test(property) && !/^(?:url\([^)]*\)|none)$/.test(value)))
                    style.push(`${property}: ${value}`);
                else to.setAttribute(property, value);
            };
            // currentColor stays so: in a symbol it is each user's own. (Not
            // where a sheet has given another colour over it.)
            const open = (property) => values[property] === values.color && /^\s*currentcolor\s*$/i.test(
                from.style.getPropertyValue(property) || from.getAttribute(property) || '');
            if (!UNDRAWN.has(name)) {
                for (const property of names) {
                    if (kept.has(property) && to.hasAttribute(property)) continue;
                    if (open(property)) {
                        to.setAttribute(property, 'currentColor');
                        continue;
                    }
                    const v = values[property];
                    if (v !== undefined && (v !== above[property] || to.hasAttribute(property))) put(property, v);
                }
                for (const property of Object.keys(own)) {
                    if (kept.has(property) && to.hasAttribute(property)) continue;
                    const v = values[property];
                    if (v === undefined || (property === 'display' && v !== 'none')) continue;
                    if (v !== own[property] || to.hasAttribute(property)) put(property, v);
                }
                const mask = [cs.getPropertyValue('mask'), cs.getPropertyValue('mask-image')].find((v) => v && v.includes('url('));
                if (mask) {
                    const at = valueOf(mask).match(/url\([^)]*\)/);
                    if (at) to.setAttribute('mask', at[0]);
                }
                const line = cs.getPropertyValue('text-decoration-line');
                if (line && line !== 'none') to.setAttribute('text-decoration', line);
                // (visible is not the default of these, and is worth saying)
                if (/^(?:svg|symbol|marker|pattern)$/.test(name) && cs.getPropertyValue('overflow') === 'visible') to.setAttribute('overflow', 'visible');
                this.geometry(from, to, cs, kept);
            }
            if (style.length) to.setAttribute('style', style.join('; '));
            else to.removeAttribute('style');
            this.links(from, to);
            for (const a of Array.from(to.attributes)) if (/^on/i.test(a.name)) to.removeAttribute(a.name);

            if (name === 'foreignObject') return;
            const inherits = { ...above, ...Object.fromEntries(names.filter((n) => values[n] !== undefined).map((n) => [n, values[n]])) };
            const kids = Array.from(from.childNodes), copies = Array.from(to.childNodes);
            kids.forEach((kid, i) => {
                if (kid.nodeType !== 1) return;
                if (kid.localName === 'script' || kid.localName === 'style') copies[i].remove();
                else if (kid.namespaceURI === SVG) this.dress(kid, copies[i], inherits);
            });
        }

        // Places and sizes a sheet set, and its transforms, as attributes.
        geometry(from, to, cs, kept) {
            for (const property of GEOMETRY[from.localName] || []) {
                if (kept.has(property)) continue;
                const v = cs.getPropertyValue(property);
                const n = parseFloat(v);
                // (0 is also what one that is not set says)
                if (!n || !/^[-+\d.e]+(?:px|%)?$/i.test(v)) continue;
                const attribute = from.getAttribute(property);
                if (v.endsWith('%')) {
                    if (attribute !== v) to.setAttribute(property, v);
                } else if (!attribute || !(Math.abs(from[property].baseVal.value - n) < 1e-3)) {
                    to.setAttribute(property, text(n));
                }
            }
            const d = from.localName === 'path' && !kept.has('d') && /^path\(\s*(["'])([\s\S]*)\1\s*\)$/.exec(cs.getPropertyValue('d') || '');
            if (d) to.setAttribute('d', d[2]);

            const styled = ['transform', 'translate', 'rotate', 'scale', 'offset-path'].some((p) => !/^(?:none)?$/.test(cs.getPropertyValue(p)));
            if (!styled || !from.transform || kept.has('transform') || from.localName === 'svg') return;
            const m = placeOf(from);
            if (!m) return;
            let w = [1, 0, 0, 1, 0, 0];
            for (const t of from.transform.baseVal) {
                const { a, b, c, d: e, e: x, f: y } = t.matrix;
                w = [w[0] * a + w[2] * b, w[1] * a + w[3] * b, w[0] * c + w[2] * e, w[1] * c + w[3] * e,
                    w[0] * x + w[2] * y + w[4], w[1] * x + w[3] * y + w[5]];
            }
            if (m.some((v, i) => Math.abs(v - w[i]) > 1e-4)) to.setAttribute('transform', `matrix(${m.map(text).join(' ')})`);
        }

        links(from, to) {
            const old = to.getAttributeNS(XLINK, 'href') || to.getAttribute('xlink:href');
            let href = to.getAttribute('href') || old;
            if (!href) return;
            // A blob: is this page's own, and gone with it.
            if (/^blob:/i.test(href)) href = g.__bro_geometry.svgExport.dataUrl(href) || href;
            if (!href.startsWith('#') && !/^[a-z][a-z\d+.-]*:/i.test(href)) {
                try { href = new g.URL(href, this.document.baseURI).href; } catch (e) { /* as it is written */ }
            }
            to.setAttribute('href', href);
            if (LINKS.has(from.localName)) to.setAttributeNS(XLINK, 'xlink:href', href);
        }

        // What `root` refers to and does not hold, put in a <defs> of it.
        gather(root, above) {
            const have = new Set(Array.from(root.querySelectorAll('[id]'), (e) => e.id));
            if (root.id) have.add(root.id);
            let defs = null;
            for (const queue = [root]; queue.length;) {
                const wanted = new Set();
                const part = queue.shift();
                for (const el of [part, ...part.querySelectorAll('*')]) {
                    if (el.namespaceURI !== SVG) continue;
                    for (const a of Array.from(el.attributes)) {
                        for (const m of a.value.matchAll(REFERENCE)) wanted.add(m[1]);
                        if (a.name === 'href' && a.value.startsWith('#') && el.localName !== 'a') wanted.add(a.value.slice(1));
                    }
                }
                for (const id of wanted) {
                    const from = have.has(id) ? null : this.document.getElementById(id);
                    have.add(id);
                    if (!from || from.namespaceURI !== SVG) continue;
                    const copy = from.cloneNode(true);
                    this.noteAnimations(from);
                    this.dress(from, copy, STANDING.has(from.localName) || !from.parentElement ? above
                        : { ...INHERITED, ...valuesOf(this.window.getComputedStyle(from.parentElement), Object.keys(INHERITED)) });
                    for (const e of copy.querySelectorAll('[id]')) have.add(e.id);
                    if (!defs) root.insertBefore(defs = this.document.createElementNS(SVG, 'defs'), root.firstChild);
                    defs.appendChild(copy);
                    queue.push(copy);
                }
            }
        }

        // The fonts of the text, in a <style>. A rule cannot give a font to a
        // keyword such as sans-serif, so where that comes first a name does.
        embedFonts(root) {
            const css = this.texts.length ? g.__bro_geometry.svgExport.fontFaces(...this.texts) : '';
            if (!css) return;
            const style = this.document.createElementNS(SVG, 'style');
            style.textContent = '\n' + css;
            root.insertBefore(style, root.firstChild);
            for (const el of [root, ...root.querySelectorAll('[font-family]')]) {
                const list = el.getAttribute('font-family') || '';
                const first = list.split(',')[0].trim().toLowerCase();
                if (css.includes(`font-family: "embedded ${first}"`)) el.setAttribute('font-family', `"embedded ${first}", ${list}`);
            }
        }

        write(root, embed) {
            const copy = root.cloneNode(true);
            this.noteAnimations(root);
            this.dress(root, copy, INHERITED);
            const cs = this.window.getComputedStyle(root);
            const outer = !root.ownerSVGElement;
            const width = outer ? parseFloat(cs.width) : root.width.animVal.value;
            const height = outer ? parseFloat(cs.height) : root.height.animVal.value;
            for (const name of ['x', 'y', 'display']) copy.removeAttribute(name);
            if (width > 0 && height > 0) {
                copy.setAttribute('width', text(width));
                copy.setAttribute('height', text(height));
                if (!copy.hasAttribute('viewBox')) copy.setAttribute('viewBox', `0 0 ${text(width)} ${text(height)}`);
            }
            this.gather(copy, { ...INHERITED, ...valuesOf(cs, Object.keys(INHERITED)) });
            if (embed) this.embedFonts(copy);
            return '<?xml version="1.0" encoding="UTF-8"?>\n' + new g.XMLSerializer().serializeToString(copy) + '\n';
        }
    }

    g.bro.svg = {
        serialize(element, options) {
            if (!element || element.nodeType !== 1 || element.namespaceURI !== SVG || element.localName !== 'svg')
                throw new TypeError('bro.svg.serialize: an <svg> element is needed');
            const { standalone = true, fonts = 'name' } = options || {};
            if (fonts !== 'name' && fonts !== 'embed') throw new TypeError(`bro.svg.serialize: fonts is 'name' or 'embed', not ${fonts}`);
            if (!standalone) return new g.XMLSerializer().serializeToString(element);
            if (!element.isConnected) throw new Error('bro.svg.serialize: the <svg> has to be in the document, which is what styles it');
            return new Writer(element).write(element, fonts === 'embed');
        },
    };
})();
