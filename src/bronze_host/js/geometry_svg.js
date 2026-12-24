// Legacy SVG geometry interfaces (Chromium-compatible): SVGMatrix, SVGPoint,
// SVGRect, SVGTransform, SVGTransformList, SVGAnimatedTransformList, and the
// SVG element methods (`getBBox`, `getCTM`, `getScreenCTM`, `createSVG*`,
// and `transform.baseVal`). Split from js/geometry.js; runs immediately after
// bro_geometry_main inside installGeometryModule().
(function () {
    'use strict';

    const g = globalThis;
    const hooks = __bro_geometry;
    const {
        domException,
        illegal,
        defineMethods,
        sinCosDeg,
        from2D,
        invert,
        MAT,
        installInterfaces,
    } = hooks._svg;
    delete hooks._svg;

    // SVGMatrix, SVGPoint and SVGRect are what Chromium's getCTM, getBBox and
    // createSVG* answer: separate interfaces with no constructor, each method
    // returning a new object of its own kind.

    const SVGM = Symbol('svgMatrix');
    function SVGMatrix() { illegal(); }
    function svgMatrix(a, b, c, d, e, f) {
        const o = Object.create(SVGMatrix.prototype);
        Object.defineProperty(o, SVGM, { value: [a, b, c, d, e, f] });
        return o;
    }
    function svgmOf(o) {
        const s = o !== null && typeof o === 'object' ? o[SVGM] : undefined;
        if (!s) throw new TypeError('Illegal invocation');
        return s;
    }
    // Either matrix kind, as six numbers.
    function sixOf(o) {
        if (o !== null && typeof o === 'object') {
            if (o[SVGM]) return o[SVGM];
            if (o[MAT]) { const m = o[MAT].m; return [m[0], m[1], m[4], m[5], m[12], m[13]]; }
        }
        throw new TypeError("parameter 1 is not of type 'SVGMatrix'.");
    }
    function svgMul(p, q) {
        return svgMatrix(p[0] * q[0] + p[2] * q[1], p[1] * q[0] + p[3] * q[1],
                         p[0] * q[2] + p[2] * q[3], p[1] * q[2] + p[3] * q[3],
                         p[0] * q[4] + p[2] * q[5] + p[4], p[1] * q[4] + p[3] * q[5] + p[5]);
    }
    ['a', 'b', 'c', 'd', 'e', 'f'].forEach((k, i) => {
        Object.defineProperty(SVGMatrix.prototype, k, {
            get() { return svgmOf(this)[i]; },
            set(v) { svgmOf(this)[i] = +v; },
            enumerable: true, configurable: true,
        });
    });
    defineMethods(SVGMatrix.prototype, {
        multiply(second) { return svgMul(svgmOf(this), sixOf(second)); },
        inverse() {
            const p = svgmOf(this);
            const inv = invert(from2D(...p), true);
            if (!inv) throw domException('The matrix is not invertible.', 'InvalidStateError');
            return svgMatrix(inv[0], inv[1], inv[4], inv[5], inv[12], inv[13]);
        },
        translate(x, y) { return svgMul(svgmOf(this), [1, 0, 0, 1, +x, +y]); },
        scale(k) { return svgMul(svgmOf(this), [+k, 0, 0, +k, 0, 0]); },
        scaleNonUniform(sx, sy) { return svgMul(svgmOf(this), [+sx, 0, 0, +sy, 0, 0]); },
        rotate(angle) {
            const [s, c] = sinCosDeg(+angle);
            return svgMul(svgmOf(this), [c, s, -s, c, 0, 0]);
        },
        rotateFromVector(x, y) {
            if (+x === 0 || +y === 0) throw domException('Arguments cannot be zero.', 'InvalidAccessError');
            const [s, c] = sinCosDeg(Math.atan2(+y, +x) * 180 / Math.PI);
            return svgMul(svgmOf(this), [c, s, -s, c, 0, 0]);
        },
        flipX() { return svgMul(svgmOf(this), [-1, 0, 0, 1, 0, 0]); },
        flipY() { return svgMul(svgmOf(this), [1, 0, 0, -1, 0, 0]); },
        skewX(angle) { return svgMul(svgmOf(this), [1, 0, Math.tan(+angle * Math.PI / 180), 1, 0, 0]); },
        skewY(angle) { return svgMul(svgmOf(this), [1, Math.tan(+angle * Math.PI / 180), 0, 1, 0, 0]); },
    });

    const SVGP = Symbol('svgPoint');
    function SVGPoint() { illegal(); }
    function svgPoint(x, y) {
        const o = Object.create(SVGPoint.prototype);
        Object.defineProperty(o, SVGP, { value: [x, y] });
        return o;
    }
    function svgpOf(o) {
        const s = o !== null && typeof o === 'object' ? o[SVGP] : undefined;
        if (!s) throw new TypeError('Illegal invocation');
        return s;
    }
    ['x', 'y'].forEach((k, i) => {
        Object.defineProperty(SVGPoint.prototype, k, {
            get() { return svgpOf(this)[i]; },
            set(v) { svgpOf(this)[i] = +v; },
            enumerable: true, configurable: true,
        });
    });
    defineMethods(SVGPoint.prototype, {
        matrixTransform(matrix) {
            const p = svgpOf(this);
            const m = sixOf(matrix);
            return svgPoint(m[0] * p[0] + m[2] * p[1] + m[4], m[1] * p[0] + m[3] * p[1] + m[5]);
        },
    });

    const SVGR = Symbol('svgRect');
    function SVGRect() { illegal(); }
    function svgRect(x, y, w, h) {
        const o = Object.create(SVGRect.prototype);
        Object.defineProperty(o, SVGR, { value: [x, y, w, h] });
        return o;
    }
    ['x', 'y', 'width', 'height'].forEach((k, i) => {
        Object.defineProperty(SVGRect.prototype, k, {
            get() {
                const s = this !== null && typeof this === 'object' ? this[SVGR] : undefined;
                if (!s) throw new TypeError('Illegal invocation');
                return s[i];
            },
            set(v) {
                const s = this !== null && typeof this === 'object' ? this[SVGR] : undefined;
                if (!s) throw new TypeError('Illegal invocation');
                s[i] = +v;
            },
            enumerable: true, configurable: true,
        });
    });

    // SVGTransform: one entry of a transform list, its matrix and kind.
    const SVGT = Symbol('svgTransform');
    function SVGTransform() { illegal(); }
    const T_TYPES = { matrix: 1, translate: 2, scale: 3, rotate: 4, skewx: 5, skewy: 6 };
    Object.assign(SVGTransform, {
        SVG_TRANSFORM_UNKNOWN: 0, SVG_TRANSFORM_MATRIX: 1, SVG_TRANSFORM_TRANSLATE: 2, SVG_TRANSFORM_SCALE: 3,
        SVG_TRANSFORM_ROTATE: 4, SVG_TRANSFORM_SKEWX: 5, SVG_TRANSFORM_SKEWY: 6,
    });
    function svgTransform(type, six, angle) {
        const o = Object.create(SVGTransform.prototype);
        Object.defineProperty(o, SVGT, { value: { type, matrix: svgMatrix(...six), angle } });
        return o;
    }
    function svgtOf(o) {
        const s = o !== null && typeof o === 'object' ? o[SVGT] : undefined;
        if (!s) throw new TypeError('Illegal invocation');
        return s;
    }
    Object.defineProperties(SVGTransform.prototype, {
        type: { get() { return svgtOf(this).type; }, enumerable: true, configurable: true },
        matrix: { get() { return svgtOf(this).matrix; }, enumerable: true, configurable: true },
        angle: { get() { return svgtOf(this).angle; }, enumerable: true, configurable: true },
    });
    defineMethods(SVGTransform.prototype, {
        setMatrix(m) { const s = svgtOf(this); s.type = 1; s.matrix = svgMatrix(...sixOf(m)); s.angle = 0; },
        setTranslate(x, y) { const s = svgtOf(this); s.type = 2; s.matrix = svgMatrix(1, 0, 0, 1, +x, +y); s.angle = 0; },
        setScale(x, y) { const s = svgtOf(this); s.type = 3; s.matrix = svgMatrix(+x, 0, 0, +y, 0, 0); s.angle = 0; },
        setRotate(a, cx, cy) {
            const s = svgtOf(this);
            const [sn, c] = sinCosDeg(+a);
            const x = +cx, y = +cy;
            s.type = 4;
            s.matrix = svgMatrix(c, sn, -sn, c, x - c * x + sn * y, y - sn * x - c * y);
            s.angle = +a;
        },
        setSkewX(a) { const s = svgtOf(this); s.type = 5; s.matrix = svgMatrix(1, 0, Math.tan(+a * Math.PI / 180), 1, 0, 0); s.angle = +a; },
        setSkewY(a) { const s = svgtOf(this); s.type = 6; s.matrix = svgMatrix(1, Math.tan(+a * Math.PI / 180), 0, 1, 0, 0); s.angle = +a; },
    });

    // The transform attribute as SVGTransforms (SVG transform syntax: unitless
    // numbers, space or comma separated, rotate with an optional centre).
    function parseSvgTransforms(text) {
        const out = [];
        const re = /\s*,?\s*(matrix|translate|scale|rotate|skewX|skewY)\s*\(([^)]*)\)/gy;
        const s = String(text || '');
        let f;
        while ((f = re.exec(s))) {
            const n = f[2].trim() === '' ? [] : f[2].trim().split(/[\s,]+/).map(Number);
            const kind = f[1].toLowerCase();
            const t = svgTransform(0, [1, 0, 0, 1, 0, 0], 0);
            switch (kind) {
                case 'matrix': t.setMatrix(svgMatrix(n[0], n[1], n[2], n[3], n[4], n[5])); break;
                case 'translate': t.setTranslate(n[0] || 0, n[1] || 0); break;
                case 'scale': t.setScale(n[0], n.length > 1 ? n[1] : n[0]); break;
                case 'rotate': t.setRotate(n[0] || 0, n[1] || 0, n[2] || 0); break;
                case 'skewx': t.setSkewX(n[0] || 0); break;
                case 'skewy': t.setSkewY(n[0] || 0); break;
            }
            svgtOf(t).type = T_TYPES[kind];
            out.push(t);
        }
        return out;
    }
    function serializeTransforms(list) {
        return list.map((t) => {
            const s = svgtOf(t);
            const m = svgmOf(s.matrix);
            switch (s.type) {
                case 2: return 'translate(' + m[4] + ' ' + m[5] + ')';
                case 3: return 'scale(' + m[0] + ' ' + m[3] + ')';
                case 4: {
                    const [sn, c] = sinCosDeg(s.angle);
                    const denom = 1 - c;
                    if (Math.abs(denom) > 1e-6) {
                        // Recover (cx, cy) from translation: tx = cx*(1-c) + cy*sn, ty = -cx*sn + cy*(1-c).
                        const det = denom * denom + sn * sn;
                        const cx = (m[4] * denom - m[5] * sn) / det;
                        const cy = (m[4] * sn + m[5] * denom) / det;
                        if (Math.abs(cx) > 1e-4 || Math.abs(cy) > 1e-4) {
                            return 'rotate(' + s.angle + ' ' + cx + ' ' + cy + ')';
                        }
                    }
                    return 'rotate(' + s.angle + ')';
                }
                case 5: return 'skewX(' + s.angle + ')';
                case 6: return 'skewY(' + s.angle + ')';
                default: return 'matrix(' + m.join(' ') + ')';
            }
        }).join(' ');
    }

    // SVGTransformList: a live view of the element's `transform` attribute.
    const SVGTL = Symbol('svgTransformList');
    function SVGTransformList() { illegal(); }
    function tlOf(o) {
        const el = o !== null && typeof o === 'object' ? o[SVGTL] : undefined;
        if (!el) throw new TypeError('Illegal invocation');
        return el;
    }
    function tlItems(o) { return parseSvgTransforms(tlOf(o).getAttribute('transform')); }
    function tlWrite(o, items) { tlOf(o).setAttribute('transform', serializeTransforms(items)); }
    Object.defineProperties(SVGTransformList.prototype, {
        numberOfItems: { get() { return tlItems(this).length; }, enumerable: true, configurable: true },
        length: { get() { return tlItems(this).length; }, enumerable: true, configurable: true },
    });
    defineMethods(SVGTransformList.prototype, {
        getItem(i) {
            const items = tlItems(this);
            const idx = Number(i);
            if (!Number.isFinite(idx) || idx < 0 || idx >= items.length) {
                throw domException('The index provided (' + i + ') is out of bounds.', 'IndexSizeError');
            }
            return items[idx | 0];
        },
        clear() { tlOf(this).removeAttribute('transform'); },
        initialize(t) { tlWrite(this, [t]); return t; },
        appendItem(t) { const items = tlItems(this); items.push(t); tlWrite(this, items); return t; },
        insertItemBefore(t, i) {
            const items = tlItems(this);
            const idx = Math.max(0, Math.min(Number.isFinite(Number(i)) ? (i | 0) : 0, items.length));
            items.splice(idx, 0, t);
            tlWrite(this, items);
            return t;
        },
        replaceItem(t, i) {
            const items = tlItems(this);
            const idx = Number(i);
            if (!Number.isFinite(idx) || idx < 0 || idx >= items.length) {
                throw domException('The index provided (' + i + ') is out of bounds.', 'IndexSizeError');
            }
            items[idx | 0] = t;
            tlWrite(this, items);
            return t;
        },
        removeItem(i) {
            const items = tlItems(this);
            const idx = Number(i);
            if (!Number.isFinite(idx) || idx < 0 || idx >= items.length) {
                throw domException('The index provided (' + i + ') is out of bounds.', 'IndexSizeError');
            }
            const [t] = items.splice(idx | 0, 1);
            tlWrite(this, items);
            return t;
        },
        createSVGTransformFromMatrix(m) { const t = svgTransform(1, [1, 0, 0, 1, 0, 0], 0); t.setMatrix(m); return t; },
        consolidate() {
            const items = tlItems(this);
            if (items.length === 0) return null;
            let six = [1, 0, 0, 1, 0, 0];
            for (const t of items) six = svgmOf(svgMul(six, svgmOf(svgtOf(t).matrix)));
            const t = svgTransform(1, six, 0);
            tlWrite(this, [t]);
            return t;
        },
    });

    function SVGAnimatedTransformList() { illegal(); }
    const SVGATL = Symbol('svgAnimatedTransformList');
    function animatedList(el) {
        const list = Object.create(SVGTransformList.prototype);
        Object.defineProperty(list, SVGTL, { value: el });
        const o = Object.create(SVGAnimatedTransformList.prototype);
        Object.defineProperty(o, SVGATL, { value: list });
        return o;
    }
    for (const k of ['baseVal', 'animVal']) {
        Object.defineProperty(SVGAnimatedTransformList.prototype, k, {
            get() { return this[SVGATL]; }, enumerable: true, configurable: true,
        });
    }

    // --- SVG element methods --------------------------------------------------

    const graphics = g.SVGGraphicsElement;
    if (typeof graphics === 'function' && graphics.prototype) {
        const ctm = (el, screen) => {
            const m = hooks.svgCTM(el, screen);
            return m ? svgMatrix(m[0], m[1], m[2], m[3], m[4], m[5]) : null;
        };
        const transformLists = new WeakMap();
        defineMethods(graphics.prototype, {
            getBBox() {
                const r = hooks.svgBBox(this);
                return r ? svgRect(r[0], r[1], r[2], r[3]) : svgRect(0, 0, 0, 0);
            },
            getCTM() { return ctm(this, false); },
            getScreenCTM() { return ctm(this, true); },
        });
        Object.defineProperty(graphics.prototype, 'transform', {
            get() {
                let l = transformLists.get(this);
                if (!l) { l = animatedList(this); transformLists.set(this, l); }
                return l;
            },
            enumerable: true, configurable: true,
        });
        const svgEl = g.SVGElement && g.SVGElement.prototype;
        if (svgEl) {
            Object.defineProperty(svgEl, 'ownerSVGElement', {
                get() {
                    for (let p = this.parentNode; p && p.nodeType === 1; p = p.parentNode) {
                        if (p.localName === 'svg' && p.namespaceURI === 'http://www.w3.org/2000/svg') return p;
                    }
                    return null;
                },
                enumerable: true, configurable: true,
            });
            Object.defineProperty(svgEl, 'viewportElement', {
                get() { return this.ownerSVGElement; }, enumerable: true, configurable: true,
            });
        }
        const shape = g.SVGGeometryElement && g.SVGGeometryElement.prototype;
        if (shape) {
            defineMethods(shape, {
                getTotalLength() { return hooks.svgLength(this); },
                getPointAtLength(distance) { const p = hooks.svgPointAt(this, +distance); return svgPoint(p[0], p[1]); },
                isPointInFill(point) { return hooks.svgInside(this, +point.x, +point.y, false); },
                isPointInStroke(point) { return hooks.svgInside(this, +point.x, +point.y, true); },
            });
        }
        const svgSvg = g.SVGSVGElement && g.SVGSVGElement.prototype;
        if (svgSvg) {
            defineMethods(svgSvg, {
                createSVGPoint() { return svgPoint(0, 0); },
                createSVGMatrix() { return svgMatrix(1, 0, 0, 1, 0, 0); },
                createSVGRect() { return svgRect(0, 0, 0, 0); },
                createSVGTransform() { return svgTransform(1, [1, 0, 0, 1, 0, 0], 0); },
                createSVGTransformFromMatrix(m) { const t = svgTransform(1, [1, 0, 0, 1, 0, 0], 0); t.setMatrix(m); return t; },
                createSVGNumber() { return { value: 0 }; },
            });
        }
    }

    installInterfaces({ SVGMatrix, SVGPoint, SVGRect, SVGTransform, SVGTransformList, SVGAnimatedTransformList });
})();
