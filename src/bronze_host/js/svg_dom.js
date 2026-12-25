// The SVG DOM's value types: SVGNumber, SVGLength, SVGAngle, SVGPoint,
// SVGRect, SVGMatrix, SVGTransform, SVGPreserveAspectRatio, the lists of them,
// and SVGAnimatedLength and its family (baseVal / animVal). The elements that
// carry them are js/svg_dom_elements.js, which runs next.
//
// THE ATTRIBUTE IS THE VALUE. An object that reflects an attribute has an
// owner, which reads the attribute's text before every read (parsing it again
// only when it is not the text last seen) and writes it after every change, so
// setAttribute and the object never disagree. A list keeps its item objects
// across such a change; an item that leaves a list keeps its value and is
// nobody's. animVal is the same over the text as animated, and read only.
//
// It takes the matrix helpers js/geometry.js left on `__bro_geometry`, and the
// engine's part from `__bro_geometry.svgDom` (host_svg_dom_hooks.cpp).
(function () {
    'use strict';

    const hooks = __bro_geometry;
    const { domException, illegal, defineMethods, sinCosDeg, from2D, invert, MAT, installInterfaces } = hooks._svg;
    delete hooks._svg;
    const engine = hooks.svgDom;

    // --- Numbers and text ----------------------------------------------------

    const MAX = Math.fround(3.4028234663852886e+38);
    const clamp = (v) => (v > MAX ? MAX : v < -MAX ? -MAX : v !== v ? 0 : v + 0);
    // Without the last digits a unit's factor leaves (48px is 12.7mm).
    const tidy = (v) => (Number.isFinite(v) ? Number(v.toPrecision(12)) : v);
    // WebIDL's float: a finite number, or a TypeError.
    function float(v) {
        const n = +v;
        if (!Number.isFinite(Math.fround(n))) throw new TypeError('The provided float value is non-finite.');
        return n + 0;
    }
    const format = (v) => String(Number((+v).toPrecision(9)));

    const NUMBER = /^[+-]?(?:\d*\.)?\d+(?:e[+-]?\d+)?$/i;

    // Numbers with white space, one comma or nothing between them, as paths
    // and points have them; null when something else is there.
    function scanNumbers(text, commaMayEnd) {
        const re = /\s*([+-]?(?:\d+\.?\d*|\.\d+)(?:e[+-]?\d+)?)\s*(,?)/iy;
        const out = [];
        let at = 0;
        let comma = false;
        while (at < text.length) {
            re.lastIndex = at;
            const m = re.exec(text);
            if (!m) break;
            out.push(clamp(Number(m[1])));
            comma = m[2] === ',';
            at = re.lastIndex;
        }
        if (text.slice(at).trim() !== '' || (comma && !commaMayEnd)) return null;
        return out;
    }

    function readOnly() {
        return domException('The object is read only.', 'NoModificationAllowedError');
    }
    function badIndex(i, length) {
        return domException('The index provided (' + i + ') is not in the list of ' + length + '.', 'IndexSizeError');
    }

    function constants(target, values) {
        for (const name of Object.keys(values)) {
            const d = { value: values[name], writable: false, enumerable: true, configurable: false };
            Object.defineProperty(target, name, d);
            Object.defineProperty(target.prototype, name, d);
        }
    }

    // --- Value objects -------------------------------------------------------
    //
    // A kind is an interface and what its values are: `raw`, an array of
    // plain values; text(raw); parse(text) for one value, parseList(text) for
    // a list of them, null for what is not one.

    const STATE = Symbol('svgValue');

    function make(kind, raw) {
        const object = Object.create(kind.proto);
        Object.defineProperty(object, STATE, {
            value: { kind, object, raw: raw || kind.initial.slice(), owner: null, el: null, axis: 2 },
        });
        return object;
    }
    function stateOf(o, kind) {
        const s = o !== null && typeof o === 'object' ? o[STATE] : undefined;
        if (!s || s.kind !== kind) throw new TypeError('Illegal invocation');
        return s;
    }
    function reading(o, kind) {
        const s = stateOf(o, kind);
        if (s.owner) s.owner.sync();
        return s;
    }
    function writing(o, kind) {
        const s = stateOf(o, kind);
        if (s.owner) {
            if (s.owner.readonly) throw readOnly();
            s.owner.sync();
        }
        return s;
    }
    function changed(s) {
        if (s.owner) s.owner.commit();
    }

    // Accessors for the entries of raw that are plain numbers.
    function numberFields(kind, names) {
        names.forEach((name, i) => {
            Object.defineProperty(kind.proto, name, {
                get() { return reading(this, kind).raw[i]; },
                set(v) {
                    const n = float(v);
                    const s = writing(this, kind);
                    s.raw[i] = n;
                    changed(s);
                },
                enumerable: true, configurable: true,
            });
        });
    }

    function SVGNumber() { illegal(); }
    const NumberKind = {
        proto: SVGNumber.prototype,
        initial: [0],
        text: (raw) => format(raw[0]),
        parseList(text) {
            const n = scanNumbers(text, false);
            return n && n.map((v) => [v]);
        },
    };
    numberFields(NumberKind, ['value']);

    // --- SVGLength -----------------------------------------------------------
    //
    // raw: the number, SVG_LENGTHTYPE_*, the unit's name; and, for a calc() or
    // var() an attribute holds, its text.

    function SVGLength() { illegal(); }
    const LENGTH = /^([+-]?(?:\d*\.)?\d+(?:e[+-]?\d+)?)(%|[a-z]*)$/i;
    const LENGTH_UNITS = ['', '', '%', 'em', 'ex', 'px', 'cm', 'mm', 'in', 'pt', 'pc'];
    const LENGTH_PX = [0, 1, 0, 0, 0, 1, 96 / 2.54, 96 / 25.4, 96, 96 / 72, 16];
    const OTHER_UNIT = /^(q|rem|ch|ic|cap|r?lh|[sld]?v(w|h|i|b|min|max))$/;

    function parseLength(text) {
        const m = LENGTH.exec(text);
        if (!m) return null;
        const name = m[2].toLowerCase();
        const unit = name === '' ? 1 : LENGTH_UNITS.indexOf(name, 2);
        if (unit < 0 && !OTHER_UNIT.test(name)) return null;
        return [clamp(Number(m[1])), unit < 0 ? 0 : unit, name];
    }
    const LengthKind = {
        proto: SVGLength.prototype,
        initial: [0, 1, ''],
        text: (raw) => raw[3] || format(raw[0]) + raw[2],
        parse(text) {
            const t = text.trim();
            if (/^(calc|min|max|clamp|var|env)\([\s\S]*\)$/i.test(t)) return [0, 0, '', t];
            return parseLength(t);
        },
        parseList(text) {
            const t = text.trim();
            if (t === '') return [];
            const out = t.split(/\s*,\s*|\s+/).map(parseLength);
            return out.includes(null) ? null : out;
        },
    };
    // User units in one of a unit.
    function unitPx(s, unit, name) {
        if (LENGTH_PX[unit]) return LENGTH_PX[unit];
        if (name === 'q') return 96 / 101.6;
        if (!s.el) return name === 'em' || name === 'rem' ? 16 : name === 'ex' ? 8 : 0;
        return unit === 2 ? engine.lengthPx(s.el, '100%', s.axis) / 100 : engine.lengthPx(s.el, '1' + name, s.axis);
    }
    function lengthValue(s) {
        const [n, unit, name, text] = s.raw;
        if (text) return s.el && !/\b(var|env)\(/i.test(text) ? engine.lengthPx(s.el, text, s.axis) : 0;
        return unit === 1 || unit === 5 ? n : tidy(n * unitPx(s, unit, name));
    }
    function lengthIn(s, px, unit, name) {
        const per = unitPx(s, unit, name);
        return per ? clamp(tidy(px / per)) : 0;
    }
    function lengthUnit(unit) {
        const u = unit & 0xffff;
        if (u < 1 || u > 10) throw domException('Cannot set value with unknown or invalid units (' + u + ').', 'NotSupportedError');
        return u;
    }
    Object.defineProperties(SVGLength.prototype, {
        unitType: { get() { return reading(this, LengthKind).raw[1]; }, enumerable: true, configurable: true },
        value: {
            get() { return clamp(lengthValue(reading(this, LengthKind))); },
            set(v) {
                const px = float(v);
                const s = writing(this, LengthKind);
                s.raw = s.raw[3] ? [px, 1, ''] : [lengthIn(s, px, s.raw[1], s.raw[2]), s.raw[1], s.raw[2]];
                changed(s);
            },
            enumerable: true, configurable: true,
        },
        valueInSpecifiedUnits: {
            get() { return reading(this, LengthKind).raw[0]; },
            set(v) {
                const n = float(v);
                const s = writing(this, LengthKind);
                s.raw = s.raw[3] ? [n, 1, ''] : [n, s.raw[1], s.raw[2]];
                changed(s);
            },
            enumerable: true, configurable: true,
        },
        valueAsString: {
            get() { return LengthKind.text(reading(this, LengthKind).raw); },
            set(v) {
                const s = writing(this, LengthKind);
                const raw = parseLength(String(v));
                if (!raw) throw domException("The value provided ('" + v + "') is invalid.", 'SyntaxError');
                s.raw = raw;
                changed(s);
            },
            enumerable: true, configurable: true,
        },
    });
    defineMethods(SVGLength.prototype, {
        newValueSpecifiedUnits(unitType, valueInSpecifiedUnits) {
            const n = float(valueInSpecifiedUnits);
            const s = writing(this, LengthKind);
            const unit = lengthUnit(unitType);
            s.raw = [n, unit, LENGTH_UNITS[unit]];
            changed(s);
        },
        convertToSpecifiedUnits(unitType) {
            if (arguments.length < 1) throw new TypeError('1 argument required, but only 0 present.');
            const s = writing(this, LengthKind);
            const unit = lengthUnit(unitType);
            s.raw = [lengthIn(s, lengthValue(s), unit, LENGTH_UNITS[unit]), unit, LENGTH_UNITS[unit]];
            changed(s);
        },
    });
    constants(SVGLength, {
        SVG_LENGTHTYPE_UNKNOWN: 0, SVG_LENGTHTYPE_NUMBER: 1, SVG_LENGTHTYPE_PERCENTAGE: 2, SVG_LENGTHTYPE_EMS: 3,
        SVG_LENGTHTYPE_EXS: 4, SVG_LENGTHTYPE_PX: 5, SVG_LENGTHTYPE_CM: 6, SVG_LENGTHTYPE_MM: 7,
        SVG_LENGTHTYPE_IN: 8, SVG_LENGTHTYPE_PT: 9, SVG_LENGTHTYPE_PC: 10,
    });

    // --- SVGAngle ------------------------------------------------------------
    //
    // raw: the number and SVG_ANGLETYPE_*, or 5 for turns, which the interface
    // has no type for.

    function SVGAngle() { illegal(); }
    const ANGLE_UNITS = ['', '', 'deg', 'rad', 'grad', 'turn'];
    const ANGLE_DEG = [0, 1, 1, 180 / Math.PI, 0.9, 360];
    const AngleKind = {
        proto: SVGAngle.prototype,
        initial: [0, 1],
        text: (raw) => format(raw[0]) + ANGLE_UNITS[raw[1]],
        parse(text) {
            const m = LENGTH.exec(text.trim());
            if (!m) return null;
            const unit = m[2] === '' ? 1 : ANGLE_UNITS.indexOf(m[2].toLowerCase(), 2);
            return unit < 0 ? null : [clamp(Number(m[1])), unit];
        },
    };
    const angleIn = (deg, unit) => clamp(unit < 3 ? deg : tidy(deg / ANGLE_DEG[unit]));
    const degrees = (raw) => (raw[1] < 3 ? raw[0] : tidy(raw[0] * ANGLE_DEG[raw[1]]));
    function angleUnit(unit) {
        const u = unit & 0xffff;
        if (u < 1 || u > 4) throw domException('Cannot set value with unknown or invalid units (' + u + ').', 'NotSupportedError');
        return u;
    }
    Object.defineProperties(SVGAngle.prototype, {
        unitType: {
            get() { const u = reading(this, AngleKind).raw[1]; return u === 5 ? 0 : u; },
            enumerable: true, configurable: true,
        },
        value: {
            get() { return clamp(degrees(reading(this, AngleKind).raw)); },
            set(v) {
                const deg = float(v);
                const s = writing(this, AngleKind);
                s.raw = [angleIn(deg, s.raw[1]), s.raw[1]];
                changed(s);
            },
            enumerable: true, configurable: true,
        },
        valueInSpecifiedUnits: {
            get() { return reading(this, AngleKind).raw[0]; },
            set(v) {
                const n = float(v);
                const s = writing(this, AngleKind);
                s.raw = [n, s.raw[1]];
                changed(s);
            },
            enumerable: true, configurable: true,
        },
        valueAsString: {
            get() { return AngleKind.text(reading(this, AngleKind).raw); },
            set(v) {
                const s = writing(this, AngleKind);
                const raw = AngleKind.parse(String(v));
                if (!raw) throw domException("The value provided ('" + v + "') is invalid.", 'SyntaxError');
                s.raw = raw;
                changed(s);
            },
            enumerable: true, configurable: true,
        },
    });
    defineMethods(SVGAngle.prototype, {
        newValueSpecifiedUnits(unitType, valueInSpecifiedUnits) {
            const n = float(valueInSpecifiedUnits);
            const s = writing(this, AngleKind);
            s.raw = [n, angleUnit(unitType)];
            changed(s);
        },
        convertToSpecifiedUnits(unitType) {
            if (arguments.length < 1) throw new TypeError('1 argument required, but only 0 present.');
            const s = writing(this, AngleKind);
            const unit = angleUnit(unitType);
            s.raw = [angleIn(degrees(s.raw), unit), unit];
            changed(s);
        },
    });
    constants(SVGAngle, {
        SVG_ANGLETYPE_UNKNOWN: 0, SVG_ANGLETYPE_UNSPECIFIED: 1, SVG_ANGLETYPE_DEG: 2, SVG_ANGLETYPE_RAD: 3,
        SVG_ANGLETYPE_GRAD: 4,
    });

    // --- SVGMatrix, SVGPoint, SVGRect ----------------------------------------

    // Six numbers of its own, or those of the transform it is the matrix of.
    const MATRIX = Symbol('svgMatrix');
    function SVGMatrix() { illegal(); }
    function svgMatrix(a, b, c, d, e, f) {
        const o = Object.create(SVGMatrix.prototype);
        Object.defineProperty(o, MATRIX, { value: { six: [a, b, c, d, e, f], transform: null } });
        return o;
    }
    function matrixState(o) {
        const s = o !== null && typeof o === 'object' ? o[MATRIX] : undefined;
        if (!s) throw new TypeError('Illegal invocation');
        return s;
    }
    function sixOfState(s) {
        return s.transform ? reading(s.transform.object, TransformKind).raw.slice(4) : s.six;
    }
    const DICTIONARY = [['a', 'm11', 1], ['b', 'm12', 0], ['c', 'm21', 0], ['d', 'm22', 1], ['e', 'm41', 0], ['f', 'm42', 0]];
    // An SVGMatrix, a DOMMatrix or a DOMMatrix2DInit, as six numbers.
    function sixOf(o) {
        if (o === undefined || o === null) return [1, 0, 0, 1, 0, 0];
        if (typeof o !== 'object') throw new TypeError("parameter 1 is not of type 'SVGMatrix'.");
        if (o[MATRIX]) return sixOfState(o[MATRIX]);
        if (o[MAT]) { const m = o[MAT].m; return [m[0], m[1], m[4], m[5], m[12], m[13]]; }
        return DICTIONARY.map(([short, long, value]) => {
            const x = o[short], y = o[long];
            if (x !== undefined && y !== undefined && +x !== +y) {
                throw new TypeError('The ' + short + ' and ' + long + ' of the matrix are not the same.');
            }
            return x !== undefined ? +x : y !== undefined ? +y : value;
        });
    }
    function times(p, q) {
        return [p[0] * q[0] + p[2] * q[1], p[1] * q[0] + p[3] * q[1],
                p[0] * q[2] + p[2] * q[3], p[1] * q[2] + p[3] * q[3],
                p[0] * q[4] + p[2] * q[5] + p[4], p[1] * q[4] + p[3] * q[5] + p[5]];
    }
    const tangent = (degreesOf) => Math.tan(degreesOf * Math.PI / 180);
    ['a', 'b', 'c', 'd', 'e', 'f'].forEach((k, i) => {
        Object.defineProperty(SVGMatrix.prototype, k, {
            get() { return sixOfState(matrixState(this))[i]; },
            set(v) {
                const n = +v;
                const m = matrixState(this);
                if (!m.transform) { m.six[i] = n; return; }
                const s = writing(m.transform.object, TransformKind);
                const six = s.raw.slice(4);
                six[i] = n;
                s.raw = [1, 0, 0, 0, ...six];
                changed(s);
            },
            enumerable: true, configurable: true,
        });
    });
    const product = (m, q) => svgMatrix(...times(sixOfState(matrixState(m)), q));
    defineMethods(SVGMatrix.prototype, {
        multiply(second) { return product(this, sixOf(second)); },
        inverse() {
            const inv = invert(from2D(...sixOfState(matrixState(this))), true);
            if (!inv) throw domException('The matrix is not invertible.', 'InvalidStateError');
            return svgMatrix(inv[0], inv[1], inv[4], inv[5], inv[12], inv[13]);
        },
        translate(x, y) { return product(this, [1, 0, 0, 1, +x, +y]); },
        scale(k) { return product(this, [+k, 0, 0, +k, 0, 0]); },
        scaleNonUniform(sx, sy) { return product(this, [+sx, 0, 0, +sy, 0, 0]); },
        rotate(angle) {
            const [s, c] = sinCosDeg(+angle);
            return product(this, [c, s, -s, c, 0, 0]);
        },
        rotateFromVector(x, y) {
            if (+x === 0 || +y === 0) throw domException('Arguments cannot be zero.', 'InvalidAccessError');
            const [s, c] = sinCosDeg(Math.atan2(+y, +x) * 180 / Math.PI);
            return product(this, [c, s, -s, c, 0, 0]);
        },
        flipX() { return product(this, [-1, 0, 0, 1, 0, 0]); },
        flipY() { return product(this, [1, 0, 0, -1, 0, 0]); },
        skewX(angle) { return product(this, [1, 0, tangent(+angle), 1, 0, 0]); },
        skewY(angle) { return product(this, [1, tangent(+angle), 0, 1, 0, 0]); },
    });

    function SVGPoint() { illegal(); }
    const PointKind = {
        proto: SVGPoint.prototype,
        initial: [0, 0],
        text: (raw) => format(raw[0]) + ' ' + format(raw[1]),
        parseList(text) {
            const n = scanNumbers(text, true);
            if (!n) return null;
            const out = [];
            for (let i = 0; i + 1 < n.length; i += 2) out.push([n[i], n[i + 1]]);
            return out;
        },
    };
    numberFields(PointKind, ['x', 'y']);
    defineMethods(SVGPoint.prototype, {
        matrixTransform(matrix) {
            const [x, y] = reading(this, PointKind).raw;
            const m = sixOf(matrix);
            return make(PointKind, [m[0] * x + m[2] * y + m[4], m[1] * x + m[3] * y + m[5]]);
        },
    });

    function SVGRect() { illegal(); }
    const RectKind = {
        proto: SVGRect.prototype,
        initial: [0, 0, 0, 0],
        text: (raw) => raw.map(format).join(' '),
        parse(text) {
            const n = scanNumbers(text, false);
            return n && n.length === 4 ? n : null;
        },
    };
    numberFields(RectKind, ['x', 'y', 'width', 'height']);

    // --- SVGTransform --------------------------------------------------------
    //
    // raw: SVG_TRANSFORM_*, the angle, the centre it turns about, and the
    // matrix.

    function SVGTransform() { illegal(); }
    function rawTransform(type, n) {
        const [p, q, r] = n;
        switch (type) {
            case 2: return [2, 0, 0, 0, 1, 0, 0, 1, p, q || 0];
            case 3: return [3, 0, 0, 0, p, 0, 0, q === undefined ? p : q, 0, 0];
            case 4: {
                const [s, c] = sinCosDeg(p);
                const x = q || 0, y = r || 0;
                return [4, p, x, y, c, s, -s, c, x - c * x + s * y, y - s * x - c * y];
            }
            case 5: return [5, p, 0, 0, 1, 0, tangent(p), 1, 0, 0];
            case 6: return [6, p, 0, 0, 1, tangent(p), 0, 1, 0, 0];
            default: return [1, 0, 0, 0, ...n];
        }
    }
    const TRANSFORMS = { matrix: [1, 6, 6], translate: [2, 1, 2], scale: [3, 1, 2], rotate: [4, 1, 3], skewX: [5, 1, 1], skewY: [6, 1, 1] };
    const TransformKind = {
        proto: SVGTransform.prototype,
        initial: [1, 0, 0, 0, 1, 0, 0, 1, 0, 0],
        text(raw) {
            const n = raw.map(format);
            switch (raw[0]) {
                case 2: return 'translate(' + n[8] + ' ' + n[9] + ')';
                case 3: return 'scale(' + n[4] + ' ' + n[7] + ')';
                case 4: return 'rotate(' + n[1] + (raw[2] || raw[3] ? ' ' + n[2] + ' ' + n[3] : '') + ')';
                case 5: return 'skewX(' + n[1] + ')';
                case 6: return 'skewY(' + n[1] + ')';
                default: return 'matrix(' + n.slice(4).join(' ') + ')';
            }
        },
        parseList(text) {
            const t = text.trim();
            const out = [];
            if (t === '' || t === 'none') return out;
            const re = /\s*(matrix|translate|scale|rotate|skewX|skewY)\s*\(([^()]*)\)\s*(,?)/y;
            let at = 0;
            let comma = false;
            while (at < t.length) {
                re.lastIndex = at;
                const m = re.exec(t);
                if (!m) return null;
                const [type, least, most] = TRANSFORMS[m[1]];
                const n = scanNumbers(m[2], false);
                if (!n || n.length < least || n.length > most || (type === 4 && n.length === 2)) return null;
                out.push(rawTransform(type, n));
                comma = m[3] === ',';
                at = re.lastIndex;
            }
            return comma ? null : out;
        },
    };
    Object.defineProperties(SVGTransform.prototype, {
        type: { get() { return reading(this, TransformKind).raw[0]; }, enumerable: true, configurable: true },
        angle: { get() { return reading(this, TransformKind).raw[1]; }, enumerable: true, configurable: true },
        matrix: {
            get() {
                const s = stateOf(this, TransformKind);
                if (!s.matrix) {
                    s.matrix = svgMatrix(1, 0, 0, 1, 0, 0);
                    s.matrix[MATRIX].transform = s;
                }
                return s.matrix;
            },
            enumerable: true, configurable: true,
        },
    });
    function setTransform(object, type, n) {
        const s = writing(object, TransformKind);
        s.raw = rawTransform(type, n);
        changed(s);
    }
    defineMethods(SVGTransform.prototype, {
        setMatrix(matrix) { setTransform(this, 1, sixOf(matrix)); },
        setTranslate(tx, ty) { setTransform(this, 2, [float(tx), float(ty)]); },
        setScale(sx, sy) { setTransform(this, 3, [float(sx), float(sy)]); },
        setRotate(angle, cx, cy) { setTransform(this, 4, [float(angle), float(cx), float(cy)]); },
        setSkewX(angle) { setTransform(this, 5, [float(angle)]); },
        setSkewY(angle) { setTransform(this, 6, [float(angle)]); },
    });
    constants(SVGTransform, {
        SVG_TRANSFORM_UNKNOWN: 0, SVG_TRANSFORM_MATRIX: 1, SVG_TRANSFORM_TRANSLATE: 2, SVG_TRANSFORM_SCALE: 3,
        SVG_TRANSFORM_ROTATE: 4, SVG_TRANSFORM_SKEWX: 5, SVG_TRANSFORM_SKEWY: 6,
    });
    const transformOf = (matrix) => make(TransformKind, rawTransform(1, sixOf(matrix)));

    // --- SVGPreserveAspectRatio ----------------------------------------------

    function SVGPreserveAspectRatio() { illegal(); }
    const ALIGN = ['', 'none', 'xMinYMin', 'xMidYMin', 'xMaxYMin', 'xMinYMid', 'xMidYMid', 'xMaxYMid', 'xMinYMax', 'xMidYMax', 'xMaxYMax'];
    const AspectKind = {
        proto: SVGPreserveAspectRatio.prototype,
        initial: [6, 1],
        text: (raw) => ALIGN[raw[0]] + (raw[1] === 2 ? ' slice' : ' meet'),
        parse(text) {
            const words = text.trim().split(/\s+/);
            const align = ALIGN.indexOf(words[0], 1);
            const how = words.length < 2 ? 1 : words[1] === 'meet' ? 1 : words[1] === 'slice' ? 2 : 0;
            return align < 0 || !how || words.length > 2 ? null : [align, how];
        },
    };
    [['align', 10], ['meetOrSlice', 2]].forEach(([name, most], i) => {
        Object.defineProperty(SVGPreserveAspectRatio.prototype, name, {
            get() { return reading(this, AspectKind).raw[i]; },
            set(v) {
                const n = v & 0xffff;
                const s = writing(this, AspectKind);
                if (n < 1 || n > most) throw new TypeError('The ' + name + ' provided (' + v + ') is not one there is.');
                s.raw[i] = n;
                changed(s);
            },
            enumerable: true, configurable: true,
        });
    });
    constants(SVGPreserveAspectRatio, {
        SVG_PRESERVEASPECTRATIO_UNKNOWN: 0, SVG_PRESERVEASPECTRATIO_NONE: 1, SVG_PRESERVEASPECTRATIO_XMINYMIN: 2,
        SVG_PRESERVEASPECTRATIO_XMIDYMIN: 3, SVG_PRESERVEASPECTRATIO_XMAXYMIN: 4, SVG_PRESERVEASPECTRATIO_XMINYMID: 5,
        SVG_PRESERVEASPECTRATIO_XMIDYMID: 6, SVG_PRESERVEASPECTRATIO_XMAXYMID: 7, SVG_PRESERVEASPECTRATIO_XMINYMAX: 8,
        SVG_PRESERVEASPECTRATIO_XMIDYMAX: 9, SVG_PRESERVEASPECTRATIO_XMAXYMAX: 10,
        SVG_MEETORSLICE_UNKNOWN: 0, SVG_MEETORSLICE_MEET: 1, SVG_MEETORSLICE_SLICE: 2,
    });

    // --- Reflecting an attribute ---------------------------------------------

    // An attribute's text, as animated for `animated`; null when absent.
    function attributeText(el, attr, animated) {
        const text = animated ? engine.animated(el, attr) : undefined;
        return text === undefined ? el.getAttribute(attr) : text;
    }

    // The object that is an attribute's one value. `spec`: kind, attr, the
    // value it has without the attribute, a length's axis (0 across, 1 down, 2
    // either), and notNegative where a value under 0 is an error.
    function single(el, spec, readonly) {
        const { kind, attr } = spec;
        const object = make(kind);
        const s = object[STATE];
        const refused = (raw) => spec.notNegative && raw[0] < 0;
        const owner = {
            readonly,
            seen: undefined,
            sync() {
                const text = attributeText(el, attr, readonly);
                if (text === owner.seen) return;
                owner.seen = text;
                const raw = text === null ? null : kind.parse(text);
                s.raw = raw && !refused(raw) ? raw : spec.initial.slice();
            },
            commit() {
                const text = kind.text(s.raw);
                owner.seen = refused(s.raw) ? undefined : text;
                el.setAttribute(attr, text);
            },
        };
        s.owner = owner;
        s.el = el;
        if (spec.axis !== undefined) s.axis = spec.axis;
        return object;
    }

    // --- Lists ---------------------------------------------------------------

    const LIST = Symbol('svgList');
    const isIndex = (k) => typeof k === 'string' && /^\d+$/.test(k);

    function listOf(o) {
        const list = o !== null && typeof o === 'object' ? o[LIST] : undefined;
        if (!list) throw new TypeError('Illegal invocation');
        return list;
    }
    function readingList(o) {
        const list = listOf(o);
        list.sync();
        return list;
    }
    function writingList(o) {
        const list = listOf(o);
        if (list.readonly) throw readOnly();
        list.sync();
        return list;
    }
    // What goes in for a value given: itself when it is no list's, else a copy.
    function entering(list, value) {
        const { kind } = list;
        if (!kind) return String(value);
        const s = value !== null && typeof value === 'object' ? value[STATE] : undefined;
        if (!s || s.kind !== kind) throw new TypeError('The value provided is not of the type this list holds.');
        if (!s.owner) return value;
        s.owner.sync();
        return make(kind, s.raw.slice());
    }
    function attach(list, item) {
        if (!list.kind) return item;
        const s = item[STATE];
        s.owner = list;
        s.el = list.el;
        s.axis = list.axis;
        return item;
    }
    function detach(list, item) {
        if (list.kind) item[STATE].owner = null;
        return item;
    }
    function within(list, i) {
        const at = i >>> 0;
        if (at >= list.items.length) throw badIndex(at, list.items.length);
        return at;
    }
    function needArguments(given, count) {
        if (given < count) throw new TypeError(count + ' arguments required, but only ' + given + ' present.');
    }

    const listMethods = {
        clear() {
            const list = writingList(this);
            if (!list.items.length) return;
            list.items.forEach((item) => detach(list, item));
            list.items = [];
            list.commit();
        },
        initialize(newItem) {
            needArguments(arguments.length, 1);
            const list = writingList(this);
            const item = entering(list, newItem);
            list.items.forEach((old) => detach(list, old));
            list.items = [attach(list, item)];
            list.commit();
            return item;
        },
        getItem(index) {
            needArguments(arguments.length, 1);
            const list = readingList(this);
            return list.items[within(list, index)];
        },
        insertItemBefore(newItem, index) {
            needArguments(arguments.length, 2);
            const list = writingList(this);
            const item = entering(list, newItem);
            list.items.splice(Math.min(index >>> 0, list.items.length), 0, attach(list, item));
            list.commit();
            return item;
        },
        replaceItem(newItem, index) {
            needArguments(arguments.length, 2);
            const list = writingList(this);
            const at = within(list, index);
            const item = entering(list, newItem);
            detach(list, list.items[at]);
            list.items[at] = attach(list, item);
            list.commit();
            return item;
        },
        removeItem(index) {
            needArguments(arguments.length, 1);
            const list = writingList(this);
            const [item] = list.items.splice(within(list, index), 1);
            list.commit();
            return detach(list, item);
        },
        appendItem(newItem) {
            needArguments(arguments.length, 1);
            const list = writingList(this);
            const item = entering(list, newItem);
            list.items.push(attach(list, item));
            list.commit();
            return item;
        },
    };
    function listInterface() {
        function List() { illegal(); }
        const count = { get() { return readingList(this).items.length; }, enumerable: true, configurable: true };
        Object.defineProperties(List.prototype, { length: count, numberOfItems: count });
        defineMethods(List.prototype, listMethods);
        Object.defineProperty(List.prototype, Symbol.iterator, {
            value: Array.prototype[Symbol.iterator], writable: true, configurable: true,
        });
        return List;
    }
    const SVGNumberList = listInterface();
    const SVGLengthList = listInterface();
    const SVGPointList = listInterface();
    const SVGTransformList = listInterface();
    const SVGStringList = listInterface();
    defineMethods(SVGTransformList.prototype, {
        createSVGTransformFromMatrix(matrix) { return transformOf(matrix); },
        consolidate() {
            const list = writingList(this);
            if (!list.items.length) return null;
            const six = list.items.reduce((m, item) => times(m, item[STATE].raw.slice(4)), [1, 0, 0, 1, 0, 0]);
            return listMethods.initialize.call(this, transformOf(svgMatrix(...six)));
        },
    });

    const indexed = {
        get(target, key, receiver) {
            return isIndex(key) ? readingList(target).items[key] : Reflect.get(target, key, receiver);
        },
        set(target, key, value, receiver) {
            if (!isIndex(key)) return Reflect.set(target, key, value, receiver);
            listMethods.replaceItem.call(target, value, key);
            return true;
        },
        has(target, key) {
            return isIndex(key) ? Number(key) < readingList(target).items.length : Reflect.has(target, key);
        },
    };

    // A list over an attribute. `spec`: Interface, kind (none for strings, with
    // a parseList and a joint of their own), attr, axis.
    function listOver(el, spec, readonly) {
        const { kind, attr } = spec;
        const parse = kind ? kind.parseList : spec.parseList;
        const list = {
            el, kind, readonly,
            axis: spec.axis === undefined ? 2 : spec.axis,
            seen: undefined,
            items: [],
            sync() {
                const text = attributeText(el, attr, readonly);
                if (text === list.seen) return;
                list.seen = text;
                const raws = (text === null ? null : parse(text)) || [];
                if (!kind) { list.items = raws; return; }
                while (list.items.length > raws.length) detach(list, list.items.pop());
                raws.forEach((raw, i) => {
                    if (i < list.items.length) list.items[i][STATE].raw = raw;
                    else list.items.push(attach(list, make(kind, raw)));
                });
            },
            commit() {
                const text = list.items.map((item) => (kind ? kind.text(item[STATE].raw) : item)).join(spec.joint || ' ');
                list.seen = text;
                el.setAttribute(attr, text);
            },
        };
        const object = Object.create(spec.Interface.prototype);
        Object.defineProperty(object, LIST, { value: list });
        return new Proxy(object, indexed);
    }

    // --- SVGAnimated* --------------------------------------------------------

    const PARTS = Symbol('svgAnimated');
    // `settable` where baseVal is a plain value rather than an object.
    function animatedInterface(settable) {
        function Animated() { illegal(); }
        const partsOf = (o) => {
            const parts = o !== null && typeof o === 'object' ? o[PARTS] : undefined;
            if (!parts) throw new TypeError('Illegal invocation');
            return parts;
        };
        const base = { get() { return partsOf(this).get(false); }, enumerable: true, configurable: true };
        if (settable) base.set = function (v) { partsOf(this).set(v); };
        Object.defineProperties(Animated.prototype, {
            baseVal: base,
            animVal: { get() { return partsOf(this).get(true); }, enumerable: true, configurable: true },
        });
        return Animated;
    }
    const SVGAnimatedLength = animatedInterface(false);
    const SVGAnimatedAngle = animatedInterface(false);
    const SVGAnimatedRect = animatedInterface(false);
    const SVGAnimatedPreserveAspectRatio = animatedInterface(false);
    const SVGAnimatedLengthList = animatedInterface(false);
    const SVGAnimatedNumberList = animatedInterface(false);
    const SVGAnimatedTransformList = animatedInterface(false);
    const SVGAnimatedNumber = animatedInterface(true);
    const SVGAnimatedInteger = animatedInterface(true);
    const SVGAnimatedEnumeration = animatedInterface(true);
    const SVGAnimatedBoolean = animatedInterface(true);
    const SVGAnimatedString = animatedInterface(true);

    function animated(Interface, parts) {
        const o = Object.create(Interface.prototype);
        Object.defineProperty(o, PARTS, { value: parts });
        return o;
    }
    // baseVal and animVal as two objects, each made when first asked for.
    function pair(Interface, build, el, spec) {
        const made = [null, null];
        return animated(Interface, {
            get(readonly) {
                const i = readonly ? 1 : 0;
                return made[i] || (made[i] = build(el, spec, readonly));
            },
        });
    }

    // Reflectors: each answers a function from an element to the object its
    // property is.

    const axisOf = (attr) => (/^(cx|fx|rx|x[12]?|dx|width|refX|markerWidth|startOffset|textLength)$/.test(attr) ? 0
        : /^(cy|fy|ry|y[12]?|dy|height|refY|markerHeight)$/.test(attr) ? 1 : 2);
    const NOT_NEGATIVE = /^(width|height|r|rx|ry|fr|markerWidth|markerHeight|textLength)$/;

    const reflect = {
        length(attr, initial = '0') {
            const spec = { kind: LengthKind, attr, initial: parseLength(initial), axis: axisOf(attr), notNegative: NOT_NEGATIVE.test(attr) };
            return (el) => pair(SVGAnimatedLength, single, el, spec);
        },
        angle(attr) {
            const spec = { kind: AngleKind, attr, initial: [0, 1] };
            return (el) => pair(SVGAnimatedAngle, single, el, spec);
        },
        rect(attr) {
            const spec = { kind: RectKind, attr, initial: [0, 0, 0, 0] };
            return (el) => pair(SVGAnimatedRect, single, el, spec);
        },
        aspectRatio(attr) {
            const spec = { kind: AspectKind, attr, initial: [6, 1] };
            return (el) => pair(SVGAnimatedPreserveAspectRatio, single, el, spec);
        },
        lengths(attr) {
            const spec = { Interface: SVGLengthList, kind: LengthKind, attr, axis: axisOf(attr) };
            return (el) => pair(SVGAnimatedLengthList, listOver, el, spec);
        },
        numbers(attr) {
            const spec = { Interface: SVGNumberList, kind: NumberKind, attr };
            return (el) => pair(SVGAnimatedNumberList, listOver, el, spec);
        },
        transforms(attr) {
            const spec = { Interface: SVGTransformList, kind: TransformKind, attr };
            return (el) => pair(SVGAnimatedTransformList, listOver, el, spec);
        },
        // The list itself, not an animated pair of them.
        points(attr, readonly) {
            const spec = { Interface: SVGPointList, kind: PointKind, attr };
            return (el) => listOver(el, spec, readonly);
        },
        strings(attr, comma) {
            const spec = {
                Interface: SVGStringList, attr, joint: comma ? ', ' : ' ',
                // Between commas there is always a string, if an empty one.
                parseList: (text) => (comma ? text.split(',').map((s) => s.trim()) : text.split(/\s+/).filter((s) => s !== '')),
            };
            return (el) => listOver(el, spec, false);
        },
        number(attr, initial = 0, percentToo = false) {
            const read = (text) => {
                const t = text === null ? '' : text.trim();
                if (percentToo && t.endsWith('%') && NUMBER.test(t.slice(0, -1))) return Number(t.slice(0, -1)) / 100;
                return NUMBER.test(t) ? Number(t) : initial;
            };
            return (el) => animated(SVGAnimatedNumber, {
                get: (anim) => clamp(read(attributeText(el, attr, anim))),
                set(v) { el.setAttribute(attr, format(float(v))); },
            });
        },
        integer(attr, initial = 0) {
            return (el) => animated(SVGAnimatedInteger, {
                get(anim) {
                    const text = attributeText(el, attr, anim);
                    return text !== null && /^\s*[+-]?\d+\s*$/.test(text) ? Number(text) | 0 : initial;
                },
                set(v) { el.setAttribute(attr, String(v | 0)); },
            });
        },
        // The first or second number of an attribute of one or two, where one
        // stands for both.
        half(attr, which, initial, whole = false) {
            const read = (el, anim) => {
                const text = attributeText(el, attr, anim);
                const n = text === null ? null : scanNumbers(text, false);
                const good = n && (n.length === 1 || n.length === 2) && !(whole && n.some((v) => v !== Math.trunc(v)));
                return good ? [n[0], n[n.length - 1]] : [initial, initial];
            };
            return (el) => animated(whole ? SVGAnimatedInteger : SVGAnimatedNumber, {
                get: (anim) => read(el, anim)[which],
                set(v) {
                    const n = read(el, false);
                    n[which] = whole ? v | 0 : float(v);
                    el.setAttribute(attr, format(n[0]) + ' ' + format(n[1]));
                },
            });
        },
        boolean(attr) {
            return (el) => animated(SVGAnimatedBoolean, {
                get: (anim) => attributeText(el, attr, anim) === 'true',
                set(v) { el.setAttribute(attr, v ? 'true' : 'false'); },
            });
        },
        string(attr) {
            return (el) => animated(SVGAnimatedString, {
                get(anim) {
                    const text = attributeText(el, attr, anim);
                    return text === null ? '' : text;
                },
                set(v) { el.setAttribute(attr, String(v)); },
            });
        },
        // href, or the xlink:href it took the place of.
        href() {
            const old = (el) => !el.hasAttribute('href') && el.hasAttribute('xlink:href');
            return (el) => animated(SVGAnimatedString, {
                get(anim) {
                    const text = attributeText(el, old(el) ? 'xlink:href' : 'href', anim);
                    return text === null ? '' : text;
                },
                set(v) {
                    if (old(el)) el.setAttributeNS('http://www.w3.org/1999/xlink', 'xlink:href', String(v));
                    else el.setAttribute('href', String(v));
                },
            });
        },
        // 1 for the first of `words`, and so on; `initial` for anything else.
        // `other`: the number of what is none of the words, and what it writes.
        enumeration(attr, words, initial, other) {
            return (el) => animated(SVGAnimatedEnumeration, {
                get(anim) {
                    const text = attributeText(el, attr, anim);
                    const at = text === null ? -1 : words.indexOf(text);
                    return at < 0 || words[at] === null ? initial : at + 1;
                },
                set(v) {
                    const n = v & 0xffff;
                    if (n < 1 || n > words.length) throw new TypeError('The enumeration value provided (' + v + ') is not one there is.');
                    el.setAttribute(attr, words[n - 1] === null ? other : words[n - 1]);
                },
            });
        },
    };

    installInterfaces({
        SVGNumber, SVGLength, SVGAngle, SVGPoint, SVGRect, SVGMatrix, SVGTransform, SVGPreserveAspectRatio,
        SVGNumberList, SVGLengthList, SVGPointList, SVGTransformList, SVGStringList,
        SVGAnimatedLength, SVGAnimatedAngle, SVGAnimatedRect, SVGAnimatedPreserveAspectRatio, SVGAnimatedLengthList,
        SVGAnimatedNumberList, SVGAnimatedTransformList, SVGAnimatedNumber, SVGAnimatedInteger,
        SVGAnimatedEnumeration, SVGAnimatedBoolean, SVGAnimatedString,
    });

    hooks._svgDom = {
        domException, illegal, defineMethods, installInterfaces, constants, float, reflect, svgMatrix, transformOf,
        number: () => make(NumberKind),
        length: () => make(LengthKind),
        angle: () => make(AngleKind),
        // `owner`: { readonly, sync(), commit() }, told of its reads and writes.
        point(x, y, owner) {
            const p = make(PointKind, [x, y]);
            if (owner) p[STATE].owner = owner;
            return p;
        },
        rect: (x, y, width, height) => make(RectKind, [x, y, width, height]),
        transform: () => make(TransformKind),
        angleText: (angle) => AngleKind.text(reading(angle, AngleKind).raw),
    };
})();
