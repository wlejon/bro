// bro.lottie.fromElement and bro.lottie.fromDrawing (docs/lottie-api.js): an
// animated element, or code that draws on a canvas, gone through a frame at a
// time and written as Lottie (js/lottie_write.js, which runs before).
(function () {
    'use strict';

    const g = globalThis;
    const N = g.__bro_lottie;
    const { write, times, map, inverse, contoursOf, moved, BLENDS } = N._write;
    delete N._write;
    const IDENTITY = [1, 0, 0, 1, 0, 0];
    const SVG = 'http://www.w3.org/2000/svg';
    const ROUND = 0.5522847498;    // a quarter circle's controls

    // --- What both give back -----------------------------------------------------

    class LottieRecording {
        constructor(data, unsupported) {
            this.data = data;
            this.unsupported = unsupported;
        }
        toJSON() { return this.data; }
        toString() { return JSON.stringify(this.data); }
        open() { return bro.lottie.open(this.data); }
    }
    function notes() {
        const list = [];
        return { list, note: (what) => { if (!list.includes(what)) list.push(what); } };
    }
    function timing(options, seconds) {
        const frameRate = options.frameRate === undefined ? 30 : +options.frameRate;
        const duration = options.duration === undefined ? seconds : +options.duration;
        if (!(frameRate > 0 && frameRate <= 240)) throw new RangeError('bro.lottie: frameRate is from 1 to 240');
        if (!(duration > 0 && duration <= 600)) throw new RangeError('bro.lottie: duration is in seconds, 600 at most');
        return { frameRate, count: Math.max(1, Math.round(duration * frameRate)) };
    }

    // --- Colours -----------------------------------------------------------------

    let scratch = null;
    function context() {
        return scratch || (scratch = g.document.createElement('canvas').getContext('2d'));
    }
    const colours = new Map();
    // [r, g, b, a] of any CSS colour, from 0 to 1.
    function colour(text) {
        let c = colours.get(text);
        if (c) return c;
        const ctx = context();
        ctx.fillStyle = '#000';
        ctx.fillStyle = text;
        const v = String(ctx.fillStyle);
        const hex = /^#([0-9a-f]{2})([0-9a-f]{2})([0-9a-f]{2})([0-9a-f]{2})?$/i.exec(v);
        if (hex) {
            c = [1, 2, 3, 4].map((i) => (hex[i] === undefined ? 1 : parseInt(hex[i], 16) / 255));
        } else {
            const n = (v.match(/-?[\d.]+(?:e-?\d+)?%?/g) || []).map((s) => (s.endsWith('%') ? parseFloat(s) / 100 : parseFloat(s)));
            const of = v.startsWith('rgb') ? 255 : 1;
            c = [(n[0] || 0) / of, (n[1] || 0) / of, (n[2] || 0) / of, n.length > 3 ? n[3] : 1];
        }
        if (colours.size > 5000) colours.clear();
        colours.set(text, c);
        return c;
    }
    const faded = (c, alpha) => [c[0], c[1], c[2], c[3] * alpha];

    // --- Outlines ----------------------------------------------------------------

    function ellipse(cx, cy, rx, ry) {
        const x = rx * ROUND, y = ry * ROUND;
        return [{
            closed: true, v: [[cx + rx, cy], [cx, cy + ry], [cx - rx, cy], [cx, cy - ry]],
            i: [[0, -y], [x, 0], [0, y], [-x, 0]], o: [[0, y], [-x, 0], [0, -y], [x, 0]],
        }];
    }
    // Corners from the top left on: [rx, ry] of each.
    function box(x, y, w, h, corners) {
        const r = corners.map(([a, b]) => [Math.max(0, Math.min(a, w / 2)), Math.max(0, Math.min(b, h / 2))]);
        const c = { closed: true, v: [], i: [], o: [] };
        const put = (px, py, i = [0, 0], o = [0, 0]) => { c.v.push([px, py]); c.i.push(i); c.o.push(o); };
        const k = ROUND, e = x + w, b = y + h;
        const [tl, tr, br, bl] = r;
        const has = ([p, q]) => p > 0 && q > 0;
        if (has(tl)) { put(x, y + tl[1], [0, 0], [0, -tl[1] * k]); put(x + tl[0], y, [-tl[0] * k, 0]); } else put(x, y);
        if (has(tr)) { put(e - tr[0], y, [0, 0], [tr[0] * k, 0]); put(e, y + tr[1], [0, -tr[1] * k]); } else put(e, y);
        if (has(br)) { put(e, b - br[1], [0, 0], [0, br[1] * k]); put(e - br[0], b, [br[0] * k, 0]); } else put(e, b);
        if (has(bl)) { put(x + bl[0], b, [0, 0], [-bl[0] * k, 0]); put(x, b - bl[1], [0, bl[1] * k]); } else put(x, b);
        return [c];
    }
    const square = [[0, 0], [0, 0], [0, 0], [0, 0]];
    const polygon = (points, closed) => (points.length < 2 ? [] : [{
        closed, v: points, i: points.map(() => [0, 0]), o: points.map(() => [0, 0]),
    }]);

    // --- Elements ----------------------------------------------------------------

    const px = (text, or = 0) => {
        const n = parseFloat(text);
        return Number.isFinite(n) ? n : or;
    };

    class Reader {
        constructor(root, note) {
            this.root = root;
            this.note = note;
            this.ids = new WeakMap();
            this.count = 0;
            this.lines = new WeakMap();    // where a text node's lines are in its element
            this.maker = g.document.createElementNS(SVG, 'path');
        }
        id(el, of = '') {
            let n = this.ids.get(el);
            if (!n) this.ids.set(el, n = ++this.count);
            return of + n;
        }
        name(el) {
            return el.id || (el.getAttribute && (el.getAttribute('aria-label') || (el.getAttribute('class') || '').split(' ')[0])) || el.localName;
        }

        frame() {
            this.items = [];
            const svg = this.root.namespaceURI === SVG;
            const at = { m: IDENTITY, alpha: 1, clips: [], of: '' };
            if (svg) this.outerSvg(this.root, at);
            else this.html(this.root, at, true);
            return this.items;
        }

        // ---- HTML ----

        html(el, at, isRoot) {
            const cs = g.getComputedStyle(el);
            if (cs.display === 'none') return;
            let m = at.m;
            if (!isRoot) {
                m = this.placeOf(el, at.m);
            } else {
                this.places = new Map();
            }
            m = times(m, this.cssTransform(cs, isRoot));
            this.places.set(el, m);
            const alpha = at.alpha * px(cs.opacity, 1);
            const here = { m, alpha, clips: at.clips, of: '' };
            const w = el.offsetWidth || 0, h = el.offsetHeight || 0;
            if (cs.filter && cs.filter !== 'none') this.note('CSS filters');
            if (cs.boxShadow && cs.boxShadow !== 'none') this.note('box shadows');
            if (cs.backgroundImage && cs.backgroundImage !== 'none') this.note('background images and gradients');

            const corners = ['borderTopLeftRadius', 'borderTopRightRadius', 'borderBottomRightRadius', 'borderBottomLeftRadius'].map((k) => {
                const [a, b] = String(cs[k] || '0').split(' ');
                const one = (v, of) => (v.endsWith('%') ? px(v) / 100 * of : px(v));
                return [one(a, w), one(b || a, h)];
            });
            const shown = cs.visibility !== 'hidden' && cs.visibility !== 'collapse';
            if (shown && w > 0 && h > 0) {
                const fill = colour(cs.backgroundColor || 'transparent');
                const edge = px(cs.borderTopWidth), edgeColour = colour(cs.borderTopColor || 'transparent');
                const edged = edge > 0 && cs.borderTopStyle !== 'none' && edgeColour[3] > 0;
                if (['Right', 'Bottom', 'Left'].some((s) => cs[`border${s}Width`] !== cs.borderTopWidth || cs[`border${s}Color`] !== cs.borderTopColor)) {
                    this.note('borders that are not the same on every side');
                }
                if (fill[3] > 0) this.put(el, here, { contours: box(0, 0, w, h, corners), fill: { color: fill } }, cs, 'b');
                if (edged) {
                    const inner = corners.map(([a, b]) => [Math.max(0, a - edge / 2), Math.max(0, b - edge / 2)]);
                    this.put(el, here, { contours: box(edge / 2, edge / 2, w - edge, h - edge, inner), stroke: { color: edgeColour }, strokeWidth: edge }, cs, 'e');
                }
            }
            if (cs.overflowX !== 'visible' || cs.overflowY !== 'visible') {
                here.clips = [...at.clips, { contours: moved(box(0, 0, w, h, corners), m), evenOdd: false }];
            }
            if (el.localName === 'img') {
                if (shown && el.naturalWidth) {
                    this.items.push({
                        id: this.id(el), name: this.name(el), kind: 'image', alpha, blend: 'normal', clips: here.clips,
                        matrix: times(m, [w / el.naturalWidth, 0, 0, h / el.naturalHeight, 0, 0]),
                        image: { src: el.getAttribute('src'), width: el.naturalWidth, height: el.naturalHeight },
                    });
                }
                return;
            }
            if (/^(canvas|video|iframe|input|textarea|select|button)$/.test(el.localName)) {
                this.note(`what is in a <${el.localName}>`);
                if (el.localName !== 'button') return;
            }
            const kids = [...el.childNodes];
            const above = (n) => (n.nodeType === 1 && g.getComputedStyle(n).position !== 'static' ? px(g.getComputedStyle(n).zIndex) : 0);
            const layered = kids.map((n, i) => [above(n), i, n]).sort((a, b) => a[0] - b[0] || a[1] - b[1]);
            for (const [, , n] of layered) {
                if (n.nodeType === 3) {
                    if (shown) this.text(n, el, here, cs);
                } else if (n.nodeType === 1) {
                    if (n.namespaceURI === SVG && n.localName === 'svg') this.svgInHtml(n, here);
                    else this.html(n, here, false);
                }
            }
        }

        // Where an element's border box is before its own transform; `m` is its
        // parent's.
        placeOf(el, m) {
            const up = el.parentNode, holder = el.offsetParent;
            const x = el.offsetLeft || 0, y = el.offsetTop || 0;
            if (holder && holder !== up && holder === up.offsetParent) {
                return times(m, [1, 0, 0, 1, x - up.offsetLeft - up.scrollLeft, y - up.offsetTop - up.scrollTop]);
            }
            const at = this.places.get(holder);
            // (From a <body> that is not positioned they count from the page.)
            if (at && holder.localName === 'body' && g.getComputedStyle(holder).position === 'static') {
                return times(at, [1, 0, 0, 1, x - holder.offsetLeft - holder.scrollLeft, y - holder.offsetTop - holder.scrollTop]);
            }
            if (at) return times(at, [1, 0, 0, 1, x + (holder.clientLeft || 0) - holder.scrollLeft, y + (holder.clientTop || 0) - holder.scrollTop]);
            // Placed by something outside the root.
            const r = el.getBoundingClientRect(), base = this.root.getBoundingClientRect();
            return [1, 0, 0, 1, r.left - base.left, r.top - base.top];
        }

        cssTransform(cs, isRoot) {
            let t = IDENTITY;
            if (isRoot) return t;    // the root is where the animation is
            if (cs.translate && cs.translate !== 'none') {
                const [x, y] = cs.translate.split(' ');
                t = times(t, [1, 0, 0, 1, px(x), px(y)]);
            }
            const turn = /(-?[\d.]+)deg/.exec(cs.rotate || '');
            if (turn) {
                const a = parseFloat(turn[1]) * Math.PI / 180;
                t = times(t, [Math.cos(a), Math.sin(a), -Math.sin(a), Math.cos(a), 0, 0]);
            }
            if (cs.scale && cs.scale !== 'none') {
                const [x, y] = cs.scale.split(' ');
                t = times(t, [px(x, 1), 0, 0, px(y === undefined ? x : y, 1), 0, 0]);
            }
            if (cs.transform && cs.transform !== 'none') {
                const n = (/\(([^)]*)\)/.exec(cs.transform) || ['', ''])[1].split(',').map(Number);
                if (n.length === 6) t = times(t, n);
                else if (n.length === 16) {
                    this.note('3D transforms');
                    t = times(t, [n[0], n[1], n[4], n[5], n[12], n[13]]);
                }
            }
            if (t === IDENTITY) return t;
            const [ox, oy] = String(cs.transformOrigin || '0 0').split(' ').map((v) => px(v));
            return times(times([1, 0, 0, 1, ox, oy], t), [1, 0, 0, 1, -ox, -oy]);
        }

        // A text node, a layer for each of its lines.
        text(node, el, at, cs) {
            if (!node.data.trim()) return;
            let lines = this.lines.get(node);
            if (!lines) this.lines.set(node, lines = this.linesOf(node, el, at, cs));
            const fill = { color: colour(cs.color) };
            lines.forEach((line, i) => {
                this.items.push({
                    id: this.id(node) + '.' + i, name: line.string, kind: 'text', alpha: at.alpha, blend: 'normal', clips: at.clips,
                    matrix: times(at.m, [1, 0, 0, 1, line.x, line.y]), fill, text: { ...this.font(cs), string: line.string },
                });
            });
        }
        font(cs) {
            return {
                family: String(cs.fontFamily || 'sans-serif').split(',')[0].trim().replace(/^["']|["']$/g, ''), size: px(cs.fontSize, 16),
                weight: px(cs.fontWeight, 400), italic: /italic|oblique/.test(cs.fontStyle || ''), align: 'left',
                spacing: px(cs.letterSpacing),
            };
        }
        // Where its lines start, in the space of its element.
        linesOf(node, el, at, cs) {
            const back = inverse(at.m);
            const base = this.root.getBoundingClientRect();
            if (!back || Math.abs(at.m[1]) > 1e-4 || Math.abs(at.m[2]) > 1e-4) {
                this.note('text that is turned in the first frame');
                return [];
            }
            const ctx = context();
            ctx.font = `${cs.fontStyle || 'normal'} ${cs.fontWeight || 400} ${cs.fontSize} ${cs.fontFamily}`;
            const metrics = ctx.measureText('x');
            const upper = cs.textTransform === 'uppercase', lower = cs.textTransform === 'lowercase';
            const range = g.document.createRange();
            const out = [];
            let line = null;
            for (const word of node.data.matchAll(/\S+/g)) {
                range.setStart(node, word.index);
                range.setEnd(node, word.index + word[0].length);
                const r = range.getBoundingClientRect();
                const string = upper ? word[0].toUpperCase() : lower ? word[0].toLowerCase() : word[0];
                if (line && Math.abs(r.top - line.top) < r.height / 2) {
                    line.string += ' ' + string;
                    continue;
                }
                const [x, y] = map(back, r.left - base.left, r.top - base.top);
                out.push(line = { top: r.top, x, y: y + (metrics.fontBoundingBoxAscent || px(cs.fontSize, 16) * 0.8), string });
            }
            return out;
        }

        // ---- SVG ----

        svgInHtml(svg, at) {
            const cs = g.getComputedStyle(svg);
            if (cs.display === 'none') return;
            const r = svg.getBoundingClientRect(), base = this.root.getBoundingClientRect();
            const [x, y] = [r.left - base.left, r.top - base.top];
            if ([1, 0, 0, 1].some((v, i) => Math.abs(at.m[i] - v) > 1e-4) || (cs.transform && cs.transform !== 'none')) {
                this.note('an <svg> in an element that is turned or scaled');
            }
            this.outerSvg(svg, { ...at, m: [1, 0, 0, 1, x + px(cs.paddingLeft) + px(cs.borderLeftWidth), y + px(cs.paddingTop) + px(cs.borderTopWidth)] });
        }

        ctm(el) {
            const m = el.getCTM && el.getCTM();
            return m ? [m.a, m.b, m.c, m.d, m.e, m.f] : IDENTITY;
        }
        // An element's own place in its parent's space.
        local(el) {
            const parent = el.parentNode;
            const up = parent && parent.namespaceURI === SVG ? inverse(this.ctm(parent)) : IDENTITY;
            return up ? times(up, this.ctm(el)) : IDENTITY;
        }

        outerSvg(svg, at) {
            const cs = g.getComputedStyle(svg);
            const inner = { ...at, m: times(at.m, this.ctm(svg)), alpha: at.alpha * px(cs.opacity, 1) };
            for (const c of svg.children) this.svg(c, inner);
        }

        svg(el, at) {
            if (el.namespaceURI !== SVG) return;
            const tag = el.localName;
            if (/^(defs|symbol|clipPath|mask|marker|pattern|linearGradient|radialGradient|stop|filter|metadata|title|desc|style|script|view|animate\w*|set)$/.test(tag)) return;
            const cs = g.getComputedStyle(el);
            if (cs.display === 'none') return;
            const here = { m: times(at.m, this.local(el)), alpha: at.alpha * px(cs.opacity, 1), clips: at.clips, of: at.of };
            if (cs.filter && cs.filter !== 'none') this.note('SVG filters');
            if (cs.mask && cs.mask !== 'none' && cs.mask !== '') this.note('SVG masks');
            const clip = this.reference(cs.clipPath);
            if (clip) here.clips = [...at.clips, this.clip(clip, el, here.m)];
            else if (cs.clipPath && cs.clipPath !== 'none') this.note('clip-path shapes');

            if (tag === 'g' || tag === 'a' || tag === 'svg') {
                for (const c of el.children) this.svg(c, here);
            } else if (tag === 'switch') {
                const first = [...el.children].find((c) => c.getBBox);
                if (first) this.svg(first, here);
            } else if (tag === 'use') {
                this.use(el, here);
            } else if (tag === 'text') {
                this.svgText(el, here);
            } else if (tag === 'image') {
                const src = el.href.animVal, w = el.width.animVal.value, h = el.height.animVal.value;
                if (src && w > 0 && h > 0) {
                    this.items.push({
                        id: this.id(el, at.of), name: this.name(el), kind: 'image', alpha: here.alpha, blend: 'normal', clips: here.clips,
                        matrix: times(here.m, [1, 0, 0, 1, el.x.animVal.value, el.y.animVal.value]), image: { src, width: w, height: h },
                    });
                }
            } else if (tag === 'foreignObject') {
                this.note('what is in a <foreignObject>');
            } else {
                if (cs.visibility === 'hidden' || cs.visibility === 'collapse') return;
                const contours = this.outline(el, cs);
                if (contours.length) this.shape(el, here, contours, cs);
            }
        }

        reference(value) {
            const m = /url\(\s*["']?[^"')]*#([^"')]+)["']?\s*\)/.exec(value || '');
            return m && g.document.getElementById(m[1]);
        }

        use(el, at) {
            const id = (el.href.animVal || '').replace(/^.*#/, '');
            const target = id && g.document.getElementById(id);
            if (!target || at.of.split('/').length > 12) return;
            let m = times(at.m, [1, 0, 0, 1, el.x.animVal.value, el.y.animVal.value]);
            const inner = { ...at, of: this.id(el, at.of) + '/' };
            if (target.localName !== 'symbol') {
                this.svg(target, { ...inner, m });
                return;
            }
            const vb = target.viewBox.animVal;
            const w = el.hasAttribute('width') ? el.width.animVal.value : 0, h = el.hasAttribute('height') ? el.height.animVal.value : 0;
            if (vb.width > 0 && vb.height > 0 && w > 0 && h > 0) {
                const s = Math.min(w / vb.width, h / vb.height);
                m = times(m, [s, 0, 0, s, (w - vb.width * s) / 2 - vb.x * s, (h - vb.height * s) / 2 - vb.y * s]);
            }
            for (const c of target.children) this.svg(c, { ...inner, m });
        }

        // A geometry property as it is now: set by a sheet, or its attribute.
        size(el, cs, name) {
            const styled = parseFloat(cs[name]);
            if (Number.isFinite(styled) && styled !== 0 && !String(cs[name]).endsWith('%')) return styled;
            return el[name] ? el[name].animVal.value : 0;
        }
        outline(el, cs) {
            const n = (name) => this.size(el, cs, name);
            switch (el.localName) {
                case 'rect': {
                    const w = n('width'), h = n('height');
                    if (!(w > 0 && h > 0)) return [];
                    let rx = n('rx'), ry = n('ry');
                    rx = rx || ry;
                    ry = ry || rx;
                    return box(n('x'), n('y'), w, h, [[rx, ry], [rx, ry], [rx, ry], [rx, ry]]);
                }
                case 'circle': { const r = n('r'); return r > 0 ? ellipse(n('cx'), n('cy'), r, r) : []; }
                case 'ellipse': {
                    const rx = n('rx'), ry = n('ry');
                    return rx > 0 || ry > 0 ? ellipse(n('cx'), n('cy'), rx || ry, ry || rx) : [];
                }
                case 'line': return polygon([[n('x1'), n('y1')], [n('x2'), n('y2')]], false);
                case 'polyline': case 'polygon': return polygon([...el.animatedPoints].map((p) => [p.x, p.y]), el.localName === 'polygon');
                case 'path': {
                    const animated = g.__bro_geometry.svgDom.animated(el, 'd');
                    const styled = /^path\(\s*(["'])([\s\S]*)\1\s*\)$/.exec(cs.d || '');
                    this.maker.setAttribute('d', animated !== undefined ? animated : styled ? styled[2] : el.getAttribute('d') || '');
                    return contoursOf(this.maker.getPathData({ normalize: true }));
                }
                default: return [];
            }
        }

        paint(el, cs, key, contours) {
            const value = String(cs[key] || 'none');
            const alpha = px(cs[key + 'Opacity'], 1);
            const server = this.reference(value);
            if (!server) {
                const rest = value.replace(/^url\([^)]*\)\s*/, '');
                if (rest === 'none' || rest === '') return null;
                if (rest.startsWith('context-')) { this.note('context-fill and context-stroke'); return null; }
                const c = colour(rest === 'currentcolor' ? cs.color : rest);
                return c[3] * alpha > 0 ? { color: faded(c, alpha) } : null;
            }
            if (!/Gradient$/.test(server.localName)) {
                this.note('patterns');
                return null;
            }
            return this.gradient(server, el, alpha, contours);
        }
        gradient(server, el, alpha) {
            // What it does not say itself is said by the one it is made from.
            const chain = [server];
            for (let s = server; chain.length < 16;) {
                const next = s.href.animVal && g.document.getElementById(s.href.animVal.replace(/^.*#/, ''));
                if (!next || chain.includes(next)) break;
                chain.push(s = next);
            }
            const said = (attr, or) => {
                const by = chain.find((s) => s.hasAttribute(attr));
                return by ? (g.__bro_geometry.svgDom.animated(by, attr) || by.getAttribute(attr)) : or;
            };
            const holder = chain.find((s) => s.querySelector('stop'));
            if (!holder) return null;
            const stops = [...holder.querySelectorAll('stop')].map((s) => {
                const cs = g.getComputedStyle(s);
                return { at: Math.min(1, Math.max(0, s.offset.animVal)), color: faded(colour(cs.stopColor || 'black'), px(cs.stopOpacity, 1)) };
            });
            if (stops.length === 1) return { color: faded(stops[0].color, alpha) };
            const boxed = said('gradientUnits', 'objectBoundingBox') !== 'userSpaceOnUse';
            const n = (attr, or) => {
                const v = said(attr, or);
                return parseFloat(v) * (String(v).trim().endsWith('%') ? 0.01 * (boxed ? 1 : this.across(el, attr)) : 1);
            };
            let m = IDENTITY;
            const turned = chain.find((s) => s.hasAttribute('gradientTransform'));
            if (turned) {
                for (const t of turned.gradientTransform.animVal) m = times(m, [t.matrix.a, t.matrix.b, t.matrix.c, t.matrix.d, t.matrix.e, t.matrix.f]);
            }
            if (boxed) {
                const b = el.getBBox();
                m = times([b.width, 0, 0, b.height, b.x, b.y], m);
            }
            if (said('spreadMethod', 'pad') !== 'pad') this.note('gradients that repeat');
            if (server.localName === 'linearGradient') {
                const from = map(m, n('x1', '0%'), n('y1', '0%'));
                // The colours stay square to the line where the box is not.
                const x = n('x2', '100%') - n('x1', '0%'), y = n('y2', '0%') - n('y1', '0%');
                const across = [m[0] * -y + m[2] * x, m[1] * -y + m[3] * x];
                const way = [m[0] * x + m[2] * y, m[1] * x + m[3] * y];
                const l = across[0] ** 2 + across[1] ** 2;
                const k = l > 0 ? (way[0] * across[0] + way[1] * across[1]) / l : 0;
                return { alpha, gradient: { kind: 'linear', stops, from, to: [from[0] + way[0] - across[0] * k, from[1] + way[1] - across[1] * k] } };
            }
            const cx = n('cx', '50%'), cy = n('cy', '50%'), r = n('r', '50%');
            const from = map(m, cx, cy);
            if (Math.abs(Math.hypot(m[0], m[1]) - Math.hypot(m[2], m[3])) > 0.01 * Math.hypot(m[0], m[1])) this.note('radial gradients that are not round');
            const grown = Math.sqrt(Math.abs(m[0] * m[3] - m[1] * m[2]));
            const [fx, fy] = map(m, n('fx', said('cx', '50%')), n('fy', said('cy', '50%')));
            const off = Math.hypot(fx - from[0], fy - from[1]) / (r * grown || 1);
            return {
                alpha, gradient: {
                    kind: 'radial', stops, from, to: [from[0] + r * grown, from[1]],
                    focus: [Math.min(99, off * 100), Math.atan2(fy - from[1], fx - from[0]) * 180 / Math.PI],
                },
            };
        }
        // What a gradient's percentage is of, in user space.
        across(el, attr) {
            const svg = el.ownerSVGElement;
            const vb = svg && svg.viewBox.animVal;
            const w = vb && vb.width ? vb.width : svg ? svg.width.animVal.value : 0;
            const h = vb && vb.height ? vb.height : svg ? svg.height.animVal.value : 0;
            return /x/.test(attr) ? w : /y/.test(attr) ? h : Math.sqrt((w * w + h * h) / 2);
        }

        shape(el, at, contours, cs) {
            const stroke = this.paint(el, cs, 'stroke', contours);
            const width = px(cs.strokeWidth, 1);
            if (['markerStart', 'markerMid', 'markerEnd'].some((k) => cs[k] && cs[k] !== 'none')) this.note('markers');
            if (cs.vectorEffect && cs.vectorEffect !== 'none' && stroke) this.note('non-scaling-stroke');
            let dash = String(cs.strokeDasharray || 'none');
            dash = dash === 'none' ? [] : dash.split(/[\s,]+/).map((v) => px(v));
            if (dash.length % 2) dash = [...dash, ...dash];
            let offset = px(cs.strokeDashoffset);
            const authored = el.pathLength ? el.pathLength.animVal : 0;
            if (authored > 0 && dash.length) {
                const k = el.getTotalLength() / authored;
                dash = dash.map((v) => v * k);
                offset *= k;
            }
            if (!dash.some((v) => v > 0)) dash = [];
            this.put(el, at, {
                contours, fill: this.paint(el, cs, 'fill', contours), evenOdd: cs.fillRule === 'evenodd', stroke: width > 0 ? stroke : null,
                strokeWidth: width, cap: cs.strokeLinecap, join: cs.strokeLinejoin, miter: px(cs.strokeMiterlimit, 4), dash, dashOffset: offset,
                strokeFirst: /^(stroke|markers stroke)/.test(cs.paintOrder || ''),
            }, cs, '');
        }

        clip(clipEl, el, m) {
            let to = m;
            if (clipEl.clipPathUnits.animVal === 2) {
                const b = el.getBBox();
                to = times(m, [b.width, 0, 0, b.height, b.x, b.y]);
            }
            const contours = [];
            let evenOdd = false;
            for (const c of clipEl.children) {
                const cs = g.getComputedStyle(c);
                evenOdd = evenOdd || cs.clipRule === 'evenodd';
                if (c.localName === 'use' || c.localName === 'text') this.note(`a <${c.localName}> in a clip path`);
                else if (c.getBBox) contours.push(...moved(this.outline(c, cs), times(to, this.local(c))));
            }
            // One with nothing in it leaves nothing.
            return { contours: contours.length ? contours : polygon([[-1e5, -1e5], [-1e5, -1e5 + 1e-3], [-1e5 + 1e-3, -1e5]], true), evenOdd };
        }

        svgText(el, at) {
            const cells = (part) => {
                if (part.querySelector('textPath') || part.localName === 'textPath') {
                    this.note('text on a path');
                    return;
                }
                if (part.children.length) {
                    if ([...part.childNodes].some((n) => n.nodeType === 3 && n.data.trim())) this.note('text with elements in the middle of it');
                    for (const c of part.children) if (c.getNumberOfChars) cells(c);
                    return;
                }
                const cs = g.getComputedStyle(part);
                const string = part.textContent.replace(/\s+/g, ' ').trim();
                if (!string || !part.getNumberOfChars() || cs.visibility === 'hidden') return;
                const start = part.getStartPositionOfChar(0);
                const fill = this.paint(el, cs, 'fill');
                if (this.paint(el, cs, 'stroke')) this.note('strokes on text');
                if (!fill) return;
                if (fill.gradient) this.note('gradients on text');
                this.items.push({
                    id: this.id(part, at.of), name: string, kind: 'text', alpha: at.alpha, blend: 'normal', clips: at.clips,
                    matrix: times(at.m, [1, 0, 0, 1, start.x, start.y]),
                    fill: fill.gradient ? { color: fill.gradient.stops[0].color } : fill, text: { ...this.font(cs), string },
                });
            };
            cells(el);
        }

        put(el, at, item, cs, part) {
            const blend = cs.mixBlendMode && BLENDS.includes(cs.mixBlendMode) ? cs.mixBlendMode : 'normal';
            if (!item.fill && !item.stroke) return;
            this.items.push({
                id: this.id(el, at.of) + part, name: this.name(el), kind: 'shape', matrix: at.m, alpha: at.alpha, blend, clips: at.clips, ...item,
            });
        }
    }

    // How long the element's animations take, one time through.
    function lengthOf(animations, root) {
        let end = 0;
        for (const a of animations) {
            const t = a.effect && a.effect.getComputedTiming ? a.effect.getComputedTiming() : null;
            if (!t) continue;
            const once = (t.delay || 0) + (Number(t.duration) || 0);
            end = Math.max(end, (Number.isFinite(t.endTime) ? t.endTime : once) / 1000);
        }
        for (const a of root.querySelectorAll('animate, animateTransform, animateMotion, set')) {
            let from = 0, simple = 0;
            try { from = a.getStartTime(); } catch (e) { from = 0; }
            try { simple = a.getSimpleDuration(); } catch (e) { simple = 0; }
            const times = parseFloat(a.getAttribute('repeatCount'));
            end = Math.max(end, Math.max(0, from) + simple * (times > 0 ? times : 1));
        }
        return end;
    }

    function fromElement(element, options = {}) {
        if (!element || element.nodeType !== 1) throw new TypeError('bro.lottie: an element is needed');
        if (!element.isConnected) throw new Error('bro.lottie: the element has to be in the document');
        const { list, note } = notes();
        const animations = element.getAnimations ? element.getAnimations({ subtree: true }) : [];
        const clocks = [element, ...element.querySelectorAll('svg')].filter((e) => e.localName === 'svg' && e.namespaceURI === SVG && !e.ownerSVGElement);
        if (element.namespaceURI === SVG && element.localName !== 'svg') throw new TypeError('bro.lottie: the <svg> itself is needed, not a part of it');
        const { frameRate, count } = timing(options, lengthOf(animations, element) || 1);
        const r = element.getBoundingClientRect();
        const width = options.width || r.width, height = options.height || r.height;
        if (!(width > 0 && height > 0)) throw new Error('bro.lottie: the element has no size');

        const before = animations.map((a) => ({ a, time: a.currentTime, running: a.playState === 'running' }));
        const clocksBefore = clocks.map((s) => ({ s, time: s.getCurrentTime(), paused: s.animationsPaused() }));
        const reader = new Reader(element, note), frames = [];
        try {
            animations.forEach((a) => a.pause());
            clocks.forEach((s) => s.pauseAnimations());
            for (let f = 0; f < count; f++) {
                const t = f / frameRate;
                animations.forEach((a) => { a.currentTime = t * 1000; });
                clocks.forEach((s) => s.setCurrentTime(t));
                if (options.step) options.step(t, f);
                frames.push(reader.frame());
            }
        } finally {
            for (const { a, time, running } of before) {
                a.currentTime = time;
                if (running) a.play();
            }
            for (const { s, time, paused } of clocksBefore) {
                s.setCurrentTime(time);
                if (!paused) s.unpauseAnimations();
            }
        }
        return new LottieRecording(write(frames, { width, height, frameRate, name: options.name || element.id, note }), list);
    }

    // --- Drawing -------------------------------------------------------------------

    class RecordedGradient {
        constructor(kind, from, to, focus) {
            this.gradient = { kind, from, to, focus, stops: [] };
        }
        addColorStop(at, c) {
            this.gradient.stops.push({ at: +at, color: colour(String(c)) });
            this.gradient.stops.sort((a, b) => a.at - b.at);
        }
    }

    // The part of CanvasRenderingContext2D that Lottie can hold.
    class RecordingContext {
        constructor(width, height, note) {
            this.canvas = { width, height };
            this._note = note;
            this._stack = [];
            Object.assign(this, {
                fillStyle: '#000000', strokeStyle: '#000000', lineWidth: 1, lineCap: 'butt', lineJoin: 'miter', miterLimit: 10, lineDashOffset: 0,
                globalAlpha: 1, globalCompositeOperation: 'source-over', font: '10px sans-serif', textAlign: 'start', textBaseline: 'alphabetic',
                shadowBlur: 0, shadowColor: 'rgba(0, 0, 0, 0)', shadowOffsetX: 0, shadowOffsetY: 0, filter: 'none', letterSpacing: '0px',
            });
            this._begin();
        }
        _begin() {
            this._items = [];
            this._stack = [];
            this._m = IDENTITY;
            this._dash = [];
            this._clips = [];
            this._path = [];
        }

        save() {
            const kept = {};
            for (const k of Object.keys(this)) if (k[0] !== '_' && k !== 'canvas') kept[k] = this[k];
            this._stack.push({ kept, m: this._m, dash: this._dash, clips: this._clips });
        }
        restore() {
            const s = this._stack.pop();
            if (!s) return;
            Object.assign(this, s.kept);
            this._m = s.m;
            this._dash = s.dash;
            this._clips = s.clips;
        }

        transform(a, b, c, d, e, f) { this._m = times(this._m, [+a, +b, +c, +d, +e, +f]); }
        translate(x, y) { this.transform(1, 0, 0, 1, x, y); }
        scale(x, y) { this.transform(x, 0, 0, y, 0, 0); }
        rotate(a) { this.transform(Math.cos(a), Math.sin(a), -Math.sin(a), Math.cos(a), 0, 0); }
        setTransform(a, b, c, d, e, f) {
            this._m = a !== null && typeof a === 'object' ? [a.a, a.b, a.c, a.d, a.e, a.f] : a === undefined ? IDENTITY : [+a, +b, +c, +d, +e, +f];
        }
        resetTransform() { this._m = IDENTITY; }
        getTransform() { return new g.DOMMatrix(this._m.slice()); }

        // The path is kept where it was drawn, whatever the transform is later.
        beginPath() { this._path = []; }
        _to(type, ...n) {
            const values = [];
            for (let i = 0; i < n.length; i += 2) values.push(...map(this._m, +n[i], +n[i + 1]));
            this._path.push({ type, values });
        }
        _last() {
            let start = [0, 0], at = null;
            for (const { type, values } of this._path) {
                if (type === 'Z') at = start;
                else at = values.slice(-2);
                if (type === 'M') start = at;
            }
            const back = at && inverse(this._m);
            return back ? map(back, at[0], at[1]) : null;
        }
        moveTo(x, y) { this._to('M', x, y); }
        lineTo(x, y) { this._to(this._path.length ? 'L' : 'M', x, y); }
        bezierCurveTo(a, b, c, d, x, y) {
            if (!this._path.length) this._to('M', a, b);
            this._to('C', a, b, c, d, x, y);
        }
        quadraticCurveTo(qx, qy, x, y) {
            if (!this._path.length) this._to('M', qx, qy);
            const [px0, py0] = this._last() || [qx, qy];
            this._to('C', px0 + (qx - px0) * 2 / 3, py0 + (qy - py0) * 2 / 3, x + (qx - x) * 2 / 3, y + (qy - y) * 2 / 3, x, y);
        }
        closePath() { if (this._path.length) this._path.push({ type: 'Z', values: [] }); }
        rect(x, y, w, h) {
            this._to('M', x, y);
            this._to('L', x + w, y);
            this._to('L', x + w, y + h);
            this._to('L', x, y + h);
            this.closePath();
        }
        roundRect(x, y, w, h, radii = 0) {
            const list = (Array.isArray(radii) ? radii : [radii]).map((r) => (typeof r === 'object' ? [r.x, r.y] : [+r, +r]));
            const [a, b = a, c = a, d = b] = list;
            const [one] = box(x, y, w, h, [a, b, c, d]);
            this._add(one);
        }
        _add({ closed, v, i, o }) {
            this._to('M', ...v[0]);
            for (let k = 1; k < v.length + (closed ? 1 : 0); k++) {
                const p = v[k - 1], q = v[k % v.length], po = o[k - 1], qi = i[k % v.length];
                this._to('C', p[0] + po[0], p[1] + po[1], q[0] + qi[0], q[1] + qi[1], q[0], q[1]);
            }
            if (closed) this.closePath();
        }
        arc(x, y, r, from, to, back) { this.ellipse(x, y, r, r, 0, from, to, back); }
        ellipse(x, y, rx, ry, turn, from, to, back = false) {
            const whole = Math.PI * 2;
            let span = to - from;
            if (!back && span >= whole) span = whole;
            else if (back && span <= -whole) span = -whole;
            else {
                span %= whole;
                if (!back && span < 0) span += whole;
                if (back && span > 0) span -= whole;
            }
            const c = Math.cos(turn), s = Math.sin(turn);
            const place = (u, v) => [x + c * rx * u - s * ry * v, y + s * rx * u + c * ry * v];
            // As many pieces whatever the angle, so that one that grows is one path.
            const step = span / 4, k = 4 / 3 * Math.tan(step / 4);
            this._to(this._path.length ? 'L' : 'M', ...place(Math.cos(from), Math.sin(from)));
            for (let i = 0; i < 4; i++) {
                const a = from + step * i, b = a + step;
                this._to('C', ...place(Math.cos(a) - k * Math.sin(a), Math.sin(a) + k * Math.cos(a)),
                    ...place(Math.cos(b) + k * Math.sin(b), Math.sin(b) - k * Math.cos(b)), ...place(Math.cos(b), Math.sin(b)));
            }
        }
        arcTo(x1, y1, x2, y2, r) {
            const p = this._last();
            if (!p) { this.moveTo(x1, y1); return; }
            const a = [p[0] - x1, p[1] - y1], b = [x2 - x1, y2 - y1];
            const la = Math.hypot(...a), lb = Math.hypot(...b), cross = a[0] * b[1] - a[1] * b[0];
            if (!la || !lb || !r || Math.abs(cross) < 1e-9) { this.lineTo(x1, y1); return; }
            const half = Math.acos(Math.max(-1, Math.min(1, (a[0] * b[0] + a[1] * b[1]) / (la * lb)))) / 2;
            const along = r / Math.tan(half), k = 4 / 3 * Math.tan((Math.PI / 2 - half) / 2) * r;
            const s = [x1 + a[0] / la * along, y1 + a[1] / la * along], e = [x1 + b[0] / lb * along, y1 + b[1] / lb * along];
            this.lineTo(s[0], s[1]);
            this._to('C', s[0] - a[0] / la * k, s[1] - a[1] / la * k, e[0] - b[0] / lb * k, e[1] - b[1] / lb * k, e[0], e[1]);
        }

        createLinearGradient(x0, y0, x1, y1) { return new RecordedGradient('linear', [+x0, +y0], [+x1, +y1], null); }
        createRadialGradient(x0, y0, r0, x1, y1, r1) {
            if (r0 > 0) this._note('radial gradients that start from a circle');
            const off = Math.hypot(x0 - x1, y0 - y1) / (r1 || 1);
            return new RecordedGradient('radial', [+x1, +y1], [x1 + r1, +y1], [Math.min(99, off * 100), Math.atan2(y0 - y1, x0 - x1) * 180 / Math.PI]);
        }
        setLineDash(list) {
            const dash = [...list].map(Number);
            this._dash = dash.length % 2 ? [...dash, ...dash] : dash;
        }
        getLineDash() { return this._dash.slice(); }

        _paint(style) {
            if (style instanceof RecordedGradient) {
                const { stops } = style.gradient;
                if (!stops.length) return null;
                if (stops.length === 1) return { color: stops[0].color };
                return { gradient: { ...style.gradient, stops: stops.slice() }, alpha: 1 };
            }
            if (typeof style !== 'string') { this._note('patterns'); return null; }
            const c = colour(style);
            return c[3] > 0 ? { color: c } : null;
        }
        _item(kind, more) {
            if (this.shadowBlur > 0 || this.shadowOffsetX || this.shadowOffsetY) {
                if (colour(this.shadowColor)[3] > 0) this._note('shadows');
            }
            if (this.filter && this.filter !== 'none') this._note('filters');
            const blend = this.globalCompositeOperation === 'source-over' ? 'normal' : this.globalCompositeOperation;
            if (!BLENDS.includes(blend)) this._note(`the composite operation ${blend}`);
            this._items.push({ id: this._items.length, name: kind, kind, matrix: this._m, alpha: this.globalAlpha, blend, clips: this._clips, ...more });
        }
        _draw(segments, more) {
            const back = inverse(this._m);
            if (!back) return;
            const contours = moved(contoursOf(segments), back);
            if (contours.length && (more.fill || more.stroke)) this._item('shape', { contours, ...more });
        }
        _stroke() {
            return {
                stroke: this._paint(this.strokeStyle), strokeWidth: this.lineWidth, cap: this.lineCap, join: this.lineJoin, miter: this.miterLimit,
                dash: this._dash, dashOffset: this.lineDashOffset,
            };
        }
        _given(args) {
            if (args.length && args[0] !== null && typeof args[0] === 'object') {
                this._note('Path2D objects');
                return null;
            }
            return this._path;
        }
        fill(...args) {
            const path = this._given(args);
            if (path) this._draw(path, { fill: this._paint(this.fillStyle), evenOdd: args.includes('evenodd') });
        }
        stroke(...args) {
            const path = this._given(args);
            if (path) this._draw(path, this._stroke());
        }
        clip(...args) {
            const path = this._given(args);
            if (path) this._clips = [...this._clips, { contours: contoursOf(path), evenOdd: args.includes('evenodd') }];
        }
        _rect(x, y, w, h) {
            const was = this._path;
            this._path = [];
            this.rect(x, y, w, h);
            const made = this._path;
            this._path = was;
            return made;
        }
        fillRect(x, y, w, h) { this._draw(this._rect(x, y, w, h), { fill: this._paint(this.fillStyle), evenOdd: false }); }
        strokeRect(x, y, w, h) { this._draw(this._rect(x, y, w, h), this._stroke()); }
        clearRect(x, y, w, h) {
            const [a, b] = [map(this._m, x, y), map(this._m, x + w, y + h)];
            const all = Math.min(a[0], b[0]) <= 0 && Math.min(a[1], b[1]) <= 0
                && Math.max(a[0], b[0]) >= this.canvas.width && Math.max(a[1], b[1]) >= this.canvas.height;
            if (all && !this._clips.length) this._items = [];
            else if (this._items.length) this._note('clearing a part of the canvas');
        }

        measureText(text) {
            const ctx = context();
            ctx.font = this.font;
            return ctx.measureText(text);
        }
        fillText(text, x, y) {
            const ctx = context();
            ctx.font = this.font;
            const m = /^(.*?)([\d.]+)px(?:\/\S+)?\s+(.+)$/.exec(ctx.font);
            if (!m) return;
            const weight = /\bbold\b/.test(m[1]) ? 700 : parseFloat((/\b([1-9]\d{0,2}|1000)\b/.exec(m[1]) || ['', '400'])[1]);
            const metrics = ctx.measureText(text), size = parseFloat(m[2]);
            const down = { top: metrics.fontBoundingBoxAscent, hanging: metrics.fontBoundingBoxAscent * 0.8, bottom: -metrics.fontBoundingBoxDescent,
                ideographic: -metrics.fontBoundingBoxDescent, middle: (metrics.fontBoundingBoxAscent - metrics.fontBoundingBoxDescent) / 2 }[this.textBaseline] || 0;
            const fill = this._paint(this.fillStyle);
            if (!fill) return;
            if (fill.gradient) this._note('gradients on text');
            this._item('text', {
                name: String(text), matrix: times(this._m, [1, 0, 0, 1, +x, y + down]), fill: fill.gradient ? { color: fill.gradient.stops[0].color } : fill,
                text: {
                    string: String(text), family: m[3].split(',')[0].trim().replace(/^["']|["']$/g, ''), size, weight, italic: /italic|oblique/.test(m[1]),
                    align: { center: 'center', right: 'right', end: 'right' }[this.textAlign] || 'left', spacing: px(this.letterSpacing),
                },
            });
        }
        strokeText() { this._note('strokes on text'); }
        drawImage(image, ...n) {
            const src = image && (image.currentSrc || image.src), w = image && (image.naturalWidth || image.width), h = image && (image.naturalHeight || image.height);
            if (!src || !w || !h) { this._note('drawing a canvas or a video'); return; }
            if (n.length === 8) { this._note('drawing a part of an image'); return; }
            const [x, y, dw = w, dh = h] = n;
            this._item('image', { matrix: times(this._m, [dw / w, 0, 0, dh / h, +x, +y]), image: { src, width: w, height: h } });
        }
        putImageData() { this._note('pixels put on the canvas'); }
    }

    function fromDrawing(draw, options = {}) {
        if (typeof draw !== 'function') throw new TypeError('bro.lottie: a function that draws is needed');
        const width = +options.width, height = +options.height;
        if (!(width > 0 && height > 0)) throw new TypeError('bro.lottie: width and height are needed');
        const { frameRate, count } = timing(options, 1);
        const { list, note } = notes();
        const ctx = new RecordingContext(width, height, note), frames = [];
        for (let f = 0; f < count; f++) {
            ctx._begin();
            draw(ctx, f / frameRate, f);
            frames.push(ctx._items);
        }
        return new LottieRecording(write(frames, { width, height, frameRate, name: options.name, note }), list);
    }

    Object.assign(bro.lottie, { fromElement, fromDrawing, LottieRecording });
})();
