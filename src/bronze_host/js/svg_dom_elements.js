// What the SVG element interfaces carry: their reflected attributes
// (`circle.r.baseVal.value`), and the methods for geometry (getBBox, getCTM,
// getTotalLength), text (getNumberOfChars, getStartPositionOfChar) and
// animation (beginElement, pauseAnimations). The value types are
// js/svg_dom.js, which runs before; the engine's part is `__bro_geometry`
// (host_geometry_hooks.cpp, host_svg_dom_hooks.cpp).
(function () {
    'use strict';

    const g = globalThis;
    const hooks = __bro_geometry;
    const kit = hooks._svgDom;
    delete hooks._svgDom;
    if (typeof g.SVGElement !== 'function') return;    // a worker has no elements
    const engine = hooks.svgDom;
    const { domException, illegal, defineMethods, installInterfaces, constants, float, reflect } = kit;

    const SVG = 'http://www.w3.org/2000/svg';
    const protoOf = (name) => g[name].prototype;

    // --- Reflected attributes ------------------------------------------------

    // The objects an element's properties are, by property: made once each, so
    // that `el.x === el.x`.
    const made = new WeakMap();
    function property(proto, name, build) {
        Object.defineProperty(proto, name, {
            get() {
                let own = made.get(this);
                if (!own) made.set(this, own = Object.create(null));
                return own[name] || (own[name] = build(this));
            },
            enumerable: true, configurable: true,
        });
    }
    // properties('SVGRectElement', { x: reflect.length('x') })
    function properties(names, table) {
        for (const name of names.split(' ')) {
            for (const key of Object.keys(table)) property(protoOf(name), key, table[key]);
        }
    }
    function lengths(names, attrs, initials = {}) {
        const table = {};
        for (const a of attrs.split(' ')) table[a] = reflect.length(a, initials[a]);
        properties(names, table);
    }
    function numbers(names, attrs, initials = {}) {
        const table = {};
        for (const a of attrs.split(' ')) table[a] = reflect.number(a, initials[a]);
        properties(names, table);
    }
    function strings(names, attrs) {
        const table = {};
        for (const a of attrs.split(' ')) table[a] = reflect.string(a);
        properties(names, table);
    }
    // Enumerations, and their constants on the interface: PREFIX + each word
    // in capitals, UNKNOWN at 0.
    function enumeration(names, key, attr, prefix, words, initial) {
        properties(names, { [key]: reflect.enumeration(attr, words, words.indexOf(initial) + 1) });
        if (!prefix) return;
        const values = { [prefix + 'UNKNOWN']: 0 };
        words.forEach((w, i) => { values[prefix + w.replace(/-/g, '_').toUpperCase()] = i + 1; });
        for (const name of names.split(' ')) constants(g[name], values);
    }

    properties('SVGElement', { className: reflect.string('class') });
    properties('SVGGraphicsElement', { transform: reflect.transforms('transform') });
    properties('SVGGraphicsElement SVGAnimationElement', {
        requiredExtensions: reflect.strings('requiredExtensions', false),
        systemLanguage: reflect.strings('systemLanguage', true),
    });
    properties('SVGGeometryElement', { pathLength: reflect.number('pathLength') });
    properties('SVGAElement SVGUseElement SVGImageElement SVGTextPathElement SVGGradientElement SVGPatternElement '
        + 'SVGFEImageElement SVGMPathElement SVGScriptElement', { href: reflect.href() });

    // Shapes
    lengths('SVGRectElement', 'x y width height rx ry');
    lengths('SVGCircleElement', 'cx cy r');
    lengths('SVGEllipseElement', 'cx cy rx ry');
    lengths('SVGLineElement', 'x1 y1 x2 y2');
    properties('SVGPolylineElement SVGPolygonElement', {
        points: reflect.points('points', false),
        animatedPoints: reflect.points('points', true),
    });

    // Structure
    lengths('SVGSVGElement', 'x y width height', { width: '100%', height: '100%' });
    lengths('SVGUseElement SVGImageElement SVGForeignObjectElement SVGPatternElement', 'x y width height');
    properties('SVGSVGElement SVGSymbolElement SVGPatternElement SVGMarkerElement SVGViewElement', {
        viewBox: reflect.rect('viewBox'),
        preserveAspectRatio: reflect.aspectRatio('preserveAspectRatio'),
    });
    properties('SVGImageElement SVGFEImageElement', { preserveAspectRatio: reflect.aspectRatio('preserveAspectRatio') });
    strings('SVGAElement', 'target');

    // Text
    lengths('SVGTextContentElement', 'textLength');
    enumeration('SVGTextContentElement', 'lengthAdjust', 'lengthAdjust', 'LENGTHADJUST_', ['spacing', 'spacingAndGlyphs'], 'spacing');
    properties('SVGTextPositioningElement', {
        x: reflect.lengths('x'), y: reflect.lengths('y'), dx: reflect.lengths('dx'), dy: reflect.lengths('dy'),
        rotate: reflect.numbers('rotate'),
    });
    lengths('SVGTextPathElement', 'startOffset');
    enumeration('SVGTextPathElement', 'method', 'method', 'TEXTPATH_METHODTYPE_', ['align', 'stretch'], 'align');
    enumeration('SVGTextPathElement', 'spacing', 'spacing', 'TEXTPATH_SPACINGTYPE_', ['auto', 'exact'], 'exact');

    // Units: numbers shared by all that have them.
    function SVGUnitTypes() { illegal(); }
    constants(SVGUnitTypes, { SVG_UNIT_TYPE_UNKNOWN: 0, SVG_UNIT_TYPE_USERSPACEONUSE: 1, SVG_UNIT_TYPE_OBJECTBOUNDINGBOX: 2 });
    installInterfaces({ SVGUnitTypes });
    const UNITS = ['userSpaceOnUse', 'objectBoundingBox'];
    const units = (names, attr, initial) => enumeration(names, attr, attr, '', UNITS, initial);

    // Paint servers, clips and masks
    units('SVGGradientElement', 'gradientUnits', 'objectBoundingBox');
    properties('SVGGradientElement', { gradientTransform: reflect.transforms('gradientTransform') });
    enumeration('SVGGradientElement', 'spreadMethod', 'spreadMethod', 'SVG_SPREADMETHOD_', ['pad', 'reflect', 'repeat'], 'pad');
    lengths('SVGLinearGradientElement', 'x1 y1 x2 y2', { x1: '0%', y1: '0%', x2: '100%', y2: '0%' });
    lengths('SVGRadialGradientElement', 'cx cy r fx fy fr', { cx: '50%', cy: '50%', r: '50%', fx: '50%', fy: '50%', fr: '0%' });
    properties('SVGStopElement', { offset: reflect.number('offset', 0, true) });
    units('SVGPatternElement', 'patternUnits', 'objectBoundingBox');
    units('SVGPatternElement', 'patternContentUnits', 'userSpaceOnUse');
    properties('SVGPatternElement', { patternTransform: reflect.transforms('patternTransform') });
    units('SVGClipPathElement', 'clipPathUnits', 'userSpaceOnUse');
    properties('SVGClipPathElement', { transform: reflect.transforms('transform') });
    const REGION = { x: '-10%', y: '-10%', width: '120%', height: '120%' };
    lengths('SVGMaskElement', 'x y width height', REGION);
    units('SVGMaskElement', 'maskUnits', 'objectBoundingBox');
    units('SVGMaskElement', 'maskContentUnits', 'userSpaceOnUse');

    // Markers
    lengths('SVGMarkerElement', 'refX refY markerWidth markerHeight', { markerWidth: '3', markerHeight: '3' });
    enumeration('SVGMarkerElement', 'markerUnits', 'markerUnits', 'SVG_MARKERUNITS_', ['userSpaceOnUse', 'strokeWidth'], 'strokeWidth');
    properties('SVGMarkerElement', {
        // Any angle is the second.
        orientType: reflect.enumeration('orient', ['auto', null, 'auto-start-reverse'], 2, '0'),
        orientAngle: reflect.angle('orient'),
    });
    constants(g.SVGMarkerElement, {
        SVG_MARKER_ORIENT_UNKNOWN: 0, SVG_MARKER_ORIENT_AUTO: 1, SVG_MARKER_ORIENT_ANGLE: 2,
        SVG_MARKER_ORIENT_AUTO_START_REVERSE: 3,
    });
    defineMethods(protoOf('SVGMarkerElement'), {
        setOrientToAuto() { this.setAttribute('orient', 'auto'); },
        setOrientToAngle(angle) { this.setAttribute('orient', kit.angleText(angle)); },
    });

    // Filters
    lengths('SVGFilterElement', 'x y width height', REGION);
    units('SVGFilterElement', 'filterUnits', 'objectBoundingBox');
    units('SVGFilterElement', 'primitiveUnits', 'userSpaceOnUse');
    const PRIMITIVES = 'Blend ColorMatrix ComponentTransfer Composite ConvolveMatrix DiffuseLighting DisplacementMap '
        + 'DropShadow Flood GaussianBlur Image Merge Morphology Offset SpecularLighting Tile Turbulence';
    const fe = (names) => names.split(' ').map((n) => 'SVGFE' + n + 'Element').join(' ');
    lengths(fe(PRIMITIVES), 'x y width height', { x: '0%', y: '0%', width: '100%', height: '100%' });
    strings(fe(PRIMITIVES), 'result');
    properties(fe('Blend ColorMatrix ComponentTransfer Composite ConvolveMatrix DiffuseLighting DisplacementMap DropShadow '
        + 'GaussianBlur MergeNode Morphology Offset SpecularLighting Tile'), { in1: reflect.string('in') });
    strings(fe('Blend Composite DisplacementMap'), 'in2');
    enumeration(fe('Blend'), 'mode', 'mode', 'SVG_FEBLEND_MODE_', ['normal', 'multiply', 'screen', 'darken', 'lighten', 'overlay',
        'color-dodge', 'color-burn', 'hard-light', 'soft-light', 'difference', 'exclusion', 'hue', 'saturation', 'color',
        'luminosity'], 'normal');
    enumeration(fe('ColorMatrix'), 'type', 'type', 'SVG_FECOLORMATRIX_TYPE_', ['matrix', 'saturate', 'hueRotate', 'luminanceToAlpha'], 'matrix');
    properties(fe('ColorMatrix'), { values: reflect.numbers('values') });
    enumeration('SVGComponentTransferFunctionElement', 'type', 'type', 'SVG_FECOMPONENTTRANSFER_TYPE_',
        ['identity', 'table', 'discrete', 'linear', 'gamma'], 'identity');
    properties('SVGComponentTransferFunctionElement', { tableValues: reflect.numbers('tableValues') });
    numbers('SVGComponentTransferFunctionElement', 'slope intercept amplitude exponent offset', { slope: 1, amplitude: 1, exponent: 1 });
    enumeration(fe('Composite'), 'operator', 'operator', 'SVG_FECOMPOSITE_OPERATOR_', ['over', 'in', 'out', 'atop', 'xor', 'arithmetic'], 'over');
    numbers(fe('Composite'), 'k1 k2 k3 k4');
    const EDGES = ['duplicate', 'wrap', 'none'];
    enumeration(fe('ConvolveMatrix'), 'edgeMode', 'edgeMode', 'SVG_EDGEMODE_', EDGES, 'duplicate');
    enumeration(fe('GaussianBlur'), 'edgeMode', 'edgeMode', 'SVG_EDGEMODE_', EDGES, 'none');
    properties(fe('ConvolveMatrix'), {
        orderX: reflect.half('order', 0, 3, true), orderY: reflect.half('order', 1, 3, true),
        kernelMatrix: reflect.numbers('kernelMatrix'),
        targetX: reflect.integer('targetX'), targetY: reflect.integer('targetY'),
        preserveAlpha: reflect.boolean('preserveAlpha'),
    });
    numbers(fe('ConvolveMatrix'), 'divisor bias', { divisor: 1 });
    properties(fe('ConvolveMatrix DiffuseLighting SpecularLighting'), {
        kernelUnitLengthX: reflect.half('kernelUnitLength', 0, 0), kernelUnitLengthY: reflect.half('kernelUnitLength', 1, 0),
    });
    numbers(fe('DiffuseLighting'), 'surfaceScale diffuseConstant', { surfaceScale: 1, diffuseConstant: 1 });
    numbers(fe('SpecularLighting'), 'surfaceScale specularConstant specularExponent',
        { surfaceScale: 1, specularConstant: 1, specularExponent: 1 });
    numbers(fe('DistantLight'), 'azimuth elevation');
    numbers(fe('PointLight SpotLight'), 'x y z');
    numbers(fe('SpotLight'), 'pointsAtX pointsAtY pointsAtZ specularExponent limitingConeAngle', { specularExponent: 1 });
    numbers(fe('DisplacementMap'), 'scale');
    const CHANNELS = ['R', 'G', 'B', 'A'];
    enumeration(fe('DisplacementMap'), 'xChannelSelector', 'xChannelSelector', 'SVG_CHANNEL_', CHANNELS, 'A');
    enumeration(fe('DisplacementMap'), 'yChannelSelector', 'yChannelSelector', '', CHANNELS, 'A');
    numbers(fe('DropShadow'), 'dx dy', { dx: 2, dy: 2 });
    numbers(fe('Offset'), 'dx dy');
    // A blur's deviations, with the method that sets both.
    for (const [name, initial] of [['DropShadow', 2], ['GaussianBlur', 0]]) {
        properties(fe(name), {
            stdDeviationX: reflect.half('stdDeviation', 0, initial), stdDeviationY: reflect.half('stdDeviation', 1, initial),
        });
        defineMethods(protoOf(fe(name)), {
            setStdDeviation(x, y) { this.setAttribute('stdDeviation', float(x) + ' ' + float(y)); },
        });
    }
    enumeration(fe('Morphology'), 'operator', 'operator', 'SVG_MORPHOLOGY_OPERATOR_', ['erode', 'dilate'], 'erode');
    properties(fe('Morphology'), { radiusX: reflect.half('radius', 0, 0), radiusY: reflect.half('radius', 1, 0) });
    properties(fe('Turbulence'), {
        baseFrequencyX: reflect.half('baseFrequency', 0, 0), baseFrequencyY: reflect.half('baseFrequency', 1, 0),
        numOctaves: reflect.integer('numOctaves', 1),
    });
    numbers(fe('Turbulence'), 'seed');
    enumeration(fe('Turbulence'), 'stitchTiles', 'stitchTiles', 'SVG_STITCHTYPE_', ['stitch', 'noStitch'], 'noStitch');
    enumeration(fe('Turbulence'), 'type', 'type', 'SVG_TURBULENCE_TYPE_', ['fractalNoise', 'turbulence'], 'turbulence');

    // --- Geometry ------------------------------------------------------------

    function getter(proto, name, get) {
        Object.defineProperty(proto, name, { get, enumerable: true, configurable: true });
    }
    getter(protoOf('SVGElement'), 'ownerSVGElement', function () {
        for (let p = this.parentNode; p && p.nodeType === 1; p = p.parentNode) {
            // What a foreignObject holds starts a tree of its own.
            if (p.namespaceURI !== SVG || p.localName === 'foreignObject') return null;
            if (p.localName === 'svg') return p;
        }
        return null;
    });
    getter(protoOf('SVGElement'), 'viewportElement', function () { return this.ownerSVGElement; });

    function ctm(el, screen) {
        const m = hooks.svgCTM(el, screen);
        return m ? kit.svgMatrix(m[0], m[1], m[2], m[3], m[4], m[5]) : null;
    }
    defineMethods(protoOf('SVGGraphicsElement'), {
        getBBox(options) {
            const { fill = true, stroke = false, markers = false, clipped = false } = options || {};
            const r = !fill || stroke || markers || clipped
                ? hooks.svgBBox(this, !!fill, !!stroke, !!markers, !!clipped) : hooks.svgBBox(this);
            return r ? kit.rect(r[0], r[1], r[2], r[3]) : kit.rect(0, 0, 0, 0);
        },
        getCTM() { return ctm(this, false); },
        getScreenCTM() { return ctm(this, true); },
    });
    const inside = (el, point, stroked) => {
        const { x = 0, y = 0 } = point || {};
        return hooks.svgInside(el, +x, +y, stroked);
    };
    defineMethods(protoOf('SVGGeometryElement'), {
        getTotalLength() { return hooks.svgLength(this); },
        getPointAtLength(distance) {
            const p = hooks.svgPointAt(this, float(distance));
            return kit.point(p[0], p[1]);
        },
        isPointInFill(point) { return inside(this, point, false); },
        isPointInStroke(point) { return inside(this, point, true); },
    });

    // --- Path data -----------------------------------------------------------
    //
    // The segments of a path's `d` attribute, { type, values }, whatever CSS
    // or an animation shows instead: up to the first error, as it is drawn.

    const PATH_COUNTS = { M: 2, L: 2, H: 1, V: 1, C: 6, S: 4, Q: 4, T: 2, A: 7, Z: 0 };
    const takes = (type) => (type.length === 1 ? PATH_COUNTS[type.toUpperCase()] : undefined);

    function parsePath(text) {
        const number = /[\s,]*([+-]?(?:\d*\.)?\d+(?:e[+-]?\d+)?)/iy;
        const flag = /[\s,]*([01])/y;
        const command = /[\s,]*([a-z])/iy;
        const out = [];
        let at = 0;
        const next = (re) => {
            re.lastIndex = at;
            const m = re.exec(text);
            if (m) at = re.lastIndex;
            return m && m[1];
        };
        let type = '';
        for (;;) {
            const letter = next(command);
            if (letter) type = letter;
            // Numbers alone go on with what came last; after a moveto, lines.
            else if (type === 'M') type = 'L';
            else if (type === 'm') type = 'l';
            const count = takes(type);
            if (count === undefined || (!count && !letter) || (!out.length && type !== 'M' && type !== 'm')) return out;
            const values = [];
            for (let i = 0; i < count; i++) {
                const n = next(count === 7 && (i === 3 || i === 4) ? flag : number);
                if (n === null) return out;
                values.push(Number(n));
            }
            out.push({ type: count ? type : 'Z', values });
        }
    }

    // An arc as curves of a quarter turn at most.
    function arcCurves(x0, y0, [r1, r2, turn, large, sweep], x, y) {
        let rx = Math.abs(r1), ry = Math.abs(r2);
        if (!rx || !ry) return [[x0, y0, x, y, x, y]];
        const phi = turn * Math.PI / 180, cos = Math.cos(phi), sin = Math.sin(phi);
        const dx = (x0 - x) / 2, dy = (y0 - y) / 2;
        const px = cos * dx + sin * dy, py = -sin * dx + cos * dy;
        const over = (px / rx) ** 2 + (py / ry) ** 2;
        if (!over) return [];
        if (over > 1) { rx *= Math.sqrt(over); ry *= Math.sqrt(over); }
        const k = Math.sqrt(Math.max(0, 1 / Math.min(over, 1) - 1)) * (!large === !sweep ? -1 : 1);
        const ux = k * rx * py / ry, uy = -k * ry * px / rx;    // the centre
        const from = Math.atan2((py - uy) / ry, (px - ux) / rx);
        let span = Math.atan2((-py - uy) / ry, (-px - ux) / rx) - from;
        if (sweep && span < 0) span += 2 * Math.PI;
        if (!sweep && span > 0) span -= 2 * Math.PI;
        const cx = cos * ux - sin * uy + (x0 + x) / 2, cy = sin * ux + cos * uy + (y0 + y) / 2;
        const count = Math.max(1, Math.ceil(Math.abs(span) / (Math.PI / 2) - 1e-6));
        const step = span / count, reach = 4 / 3 * Math.tan(step / 4);
        const place = (u, v) => [cx + cos * rx * u - sin * ry * v, cy + sin * rx * u + cos * ry * v];
        const out = [];
        for (let i = 0; i < count; i++) {
            const a = from + i * step, b = a + step;
            const ca = Math.cos(a), sa = Math.sin(a), cb = Math.cos(b), sb = Math.sin(b);
            out.push([...place(ca - reach * sa, sa + reach * ca), ...place(cb + reach * sb, sb - reach * cb),
                ...(i === count - 1 ? [x, y] : place(cb, sb))]);
        }
        return out;
    }

    // The same outline in absolute M, L, C and Z alone. `each(i, segment, from)`
    // is told which of `segments` each came of and where it starts.
    function normalized(segments, each) {
        let x = 0, y = 0, startX = 0, startY = 0;
        let cx = 0, cy = 0, last = '';    // the control point a smooth curve mirrors
        segments.forEach(({ type, values }, index) => {
            const op = type.toUpperCase();
            const put = (kind, v) => {
                each(index, { type: kind, values: v }, [x, y]);
                if (v.length) [x, y] = v.slice(-2);
            };
            let v = values;
            if (type !== op) {
                if (op === 'H') v = [v[0] + x];
                else if (op === 'V') v = [v[0] + y];
                else if (op === 'A') v = [...v.slice(0, 5), v[5] + x, v[6] + y];
                else v = v.map((n, i) => n + (i % 2 ? y : x));
            }
            const mirror = (kinds) => (kinds.includes(last) ? [2 * x - cx, 2 * y - cy] : [x, y]);
            switch (op) {
                case 'M': put('M', v); [startX, startY] = v; break;
                case 'L': put('L', v); break;
                case 'H': put('L', [v[0], y]); break;
                case 'V': put('L', [x, v[0]]); break;
                case 'C': case 'S': {
                    const six = op === 'C' ? v : [...mirror(['C', 'S']), ...v];
                    cx = six[2]; cy = six[3];
                    put('C', six);
                    break;
                }
                case 'Q': case 'T': {
                    const [qx, qy] = op === 'Q' ? v : mirror(['Q', 'T']);
                    const [ex, ey] = v.slice(-2);
                    cx = qx; cy = qy;
                    put('C', [x + (qx - x) * 2 / 3, y + (qy - y) * 2 / 3, ex + (qx - ex) * 2 / 3, ey + (qy - ey) * 2 / 3, ex, ey]);
                    break;
                }
                case 'A': for (const six of arcCurves(x, y, v, v[5], v[6])) put('C', six); break;
                case 'Z': put('Z', []); x = startX; y = startY; break;
            }
            last = op;
        });
    }

    // Gauss and Legendre's five points, over eighths of the curve.
    const GAUSS = [[0, 128 / 225], [0.5384693101056831, 0.47862867049936647], [-0.5384693101056831, 0.47862867049936647],
        [0.906179845938664, 0.23692688505618908], [-0.906179845938664, 0.23692688505618908]];
    function curveLength([x0, y0], [x1, y1, x2, y2, x3, y3]) {
        let sum = 0;
        for (let i = 0; i < 8; i++) {
            for (const [at, weight] of GAUSS) {
                const t = (i + 0.5 + at / 2) / 8, s = 1 - t;
                const slope = (a, b, c, d) => 3 * (s * s * (b - a) + 2 * s * t * (c - b) + t * t * (d - c));
                sum += weight * Math.hypot(slope(x0, x1, x2, x3), slope(y0, y1, y2, y3));
            }
        }
        return sum / 16;
    }

    // The fewest digits that say the same float.
    function floatText(v) {
        for (let digits = 1; digits < 9; digits++) {
            const n = Number(v.toPrecision(digits));
            if (Math.fround(n) === v) return String(n);
        }
        return String(Number(v.toPrecision(9)));
    }
    // WebIDL's sequence<SVGPathSegment>.
    function segmentsOf(given) {
        const all = (list, what) => {
            if (list === null || typeof list !== 'object' || typeof list[Symbol.iterator] !== 'function') {
                throw new TypeError(what + ' is not a sequence.');
            }
            return [...list];
        };
        return all(given, 'The path data').map((segment) => {
            if (segment === null || typeof segment !== 'object') throw new TypeError('A path segment is not an object.');
            const { type, values } = segment;
            if (type === undefined || values === undefined) throw new TypeError('A path segment needs a type and values.');
            return { type: String(type), values: all(values, "A path segment's values").map((v) => Math.fround(v)) };
        });
    }
    function wellFormed({ type, values }, i) {
        const count = takes(type);
        if (count === undefined || values.length !== count || !values.every(Number.isFinite)) return false;
        if (count === 7 && !values.slice(3, 5).every((v) => v === 0 || v === 1)) return false;
        return i > 0 || type === 'M' || type === 'm';
    }

    defineMethods(protoOf('SVGPathElement'), {
        getPathData(settings) {
            const segments = parsePath(this.getAttribute('d') || '');
            if (!settings || !settings.normalize) return segments;
            const out = [];
            normalized(segments, (index, segment) => out.push(segment));
            return out;
        },
        // What is not a segment ends the path there.
        setPathData(pathData) {
            if (arguments.length < 1) throw new TypeError('1 argument required, but only 0 present.');
            const segments = segmentsOf(pathData);
            const bad = segments.findIndex((s, i) => !wellFormed(s, i));
            const text = (bad < 0 ? segments : segments.slice(0, bad))
                .map(({ type, values }) => (values.length ? [type, ...values.map(floatText)].join(' ') : 'Z')).join(' ');
            if (text) this.setAttribute('d', text);
            else this.removeAttribute('d');
        },
        getPathSegmentAtLength(distance) {
            if (arguments.length < 1) throw new TypeError('1 argument required, but only 0 present.');
            const wanted = float(distance);
            const segments = parsePath(this.getAttribute('d') || '');
            if (!segments.length) return null;
            const ends = segments.map(() => 0);
            let length = 0;
            let start = [0, 0];
            normalized(segments, (index, { type, values }, from) => {
                if (type === 'M') start = values;
                else if (type === 'C') length += curveLength(from, values);
                else {
                    const [x, y] = type === 'Z' ? start : values;
                    length += Math.hypot(x - from[0], y - from[1]);
                }
                ends[index] = length;
            });
            // (an arc from a place to itself has no curves)
            for (let i = 1; i < ends.length; i++) ends[i] = Math.max(ends[i], ends[i - 1]);
            return segments[ends.findIndex((end) => end >= Math.min(wanted, length))];
        },
    });

    // --- Text ----------------------------------------------------------------
    //
    // A character is a UTF-16 unit of the text as shown, white space
    // collapsed; engine.textChars has ten numbers for each.

    const PER = 10;
    // The numbers of character `i`, or the error for one there is not.
    function charAt(el, i) {
        const all = engine.textChars(el);
        const at = (i >>> 0) * PER;
        if (at >= all.length) {
            throw domException('The charnum provided (' + (i >>> 0) + ') is not under the number of characters (' + all.length / PER + ').', 'IndexSizeError');
        }
        return all.slice(at, at + PER);
    }
    function advances(all, from, to) {
        let sum = 0;
        for (let i = from; i < to; i++) sum += all[i * PER + 9];
        return sum;
    }
    // A range over characters `from` to `to` of `el` as shown: the text nodes'
    // own units, less the white space that is collapsed away.
    function rangeOf(el, from, to) {
        let spaced = el;
        while (spaced && spaced.nodeType === 1 && !spaced.hasAttribute('xml:space')) spaced = spaced.parentNode;
        const keep = /^(pre|pre-wrap|break-spaces)$/.test(g.getComputedStyle(el).whiteSpace)
            || (spaced !== null && spaced.nodeType === 1 && spaced.getAttribute('xml:space') === 'preserve');
        const range = g.document.createRange();
        let shown = 0;
        let space = true;    // what came last was white space, or nothing did
        let started = false;
        const visit = (node) => {
            for (let n = node.firstChild; n; n = n.nextSibling) {
                if (n.nodeType === 1) { if (visit(n)) return true; continue; }
                if (n.nodeType !== 3) continue;
                const text = n.data;
                for (let i = 0; i < text.length; i++) {
                    const white = /\s/.test(text[i]);
                    if (!keep && white && space) continue;
                    space = white;
                    if (shown === from) { range.setStart(n, i); started = true; }
                    shown++;
                    if (started) range.setEnd(n, i + 1);
                    if (shown === to) return true;
                }
            }
            return false;
        };
        visit(el);
        return started ? range : null;
    }
    defineMethods(protoOf('SVGTextContentElement'), {
        getNumberOfChars() { return engine.textChars(this).length / PER; },
        getComputedTextLength() {
            const all = engine.textChars(this);
            return advances(all, 0, all.length / PER);
        },
        getSubStringLength(charnum, nchars) {
            if (arguments.length < 2) throw new TypeError('2 arguments required, but only ' + arguments.length + ' present.');
            const all = engine.textChars(this);
            const count = all.length / PER;
            const from = charnum >>> 0;
            if (from >= count) throw domException('The charnum provided (' + from + ') is not under the number of characters (' + count + ').', 'IndexSizeError');
            return advances(all, from, Math.min(count, from + (nchars >>> 0)));
        },
        getStartPositionOfChar(charnum) { const c = charAt(this, charnum); return kit.point(c[0], c[1]); },
        getEndPositionOfChar(charnum) { const c = charAt(this, charnum); return kit.point(c[2], c[3]); },
        getRotationOfChar(charnum) { return charAt(this, charnum)[4]; },
        getExtentOfChar(charnum) { const c = charAt(this, charnum); return kit.rect(c[5], c[6], c[7], c[8]); },
        // The last drawn, which is on top, where cells overlap.
        getCharNumAtPosition(point) {
            const { x = 0, y = 0 } = point || {};
            const all = engine.textChars(this);
            for (let i = all.length / PER - 1; i >= 0; i--) {
                const at = i * PER;
                const left = all[at + 5], top = all[at + 6];
                if (x < left || y < top || x > left + all[at + 7] || y > top + all[at + 8]) continue;
                // The second unit of a pair is the first's character.
                while (i > 0 && all[i * PER + 9] === 0 && all[i * PER] === all[(i - 1) * PER]
                       && all[i * PER + 5] === all[(i - 1) * PER + 5] && all[i * PER + 7] > 0) i--;
                return i;
            }
            return -1;
        },
        selectSubString(charnum, nchars) {
            charAt(this, charnum);
            const from = charnum >>> 0;
            const selection = g.getSelection();
            if (!selection) return;
            selection.removeAllRanges();
            const length = nchars >>> 0;
            const range = length ? rangeOf(this, from, from + length) : null;
            if (range) selection.addRange(range);
        },
    });

    // --- Animation -----------------------------------------------------------

    const animation = protoOf('SVGAnimationElement');
    getter(animation, 'targetElement', function () { return engine.targetOf(this); });
    defineMethods(animation, {
        beginElement() { engine.beginAt(this, 0); },
        beginElementAt(offset) { engine.beginAt(this, float(offset)); },
        endElement() { engine.endAt(this, 0); },
        endElementAt(offset) { engine.endAt(this, float(offset)); },
        getStartTime() {
            const t = engine.startTime(this);
            if (t !== t) throw domException('No current interval.', 'InvalidStateError');
            return t;
        },
        getCurrentTime() { return engine.time(this); },
        getSimpleDuration() {
            const t = engine.simpleDuration(this);
            if (t !== t) throw domException('No simple duration defined.', 'NotSupportedError');
            return t;
        },
    });

    const svg = protoOf('SVGSVGElement');
    defineMethods(svg, {
        pauseAnimations() { engine.setPaused(this, true); },
        unpauseAnimations() { engine.setPaused(this, false); },
        animationsPaused() { return engine.paused(this); },
        getCurrentTime() { return engine.time(this); },
        setCurrentTime(seconds) { engine.setTime(this, float(seconds)); },
        createSVGNumber() { return kit.number(); },
        createSVGLength() { return kit.length(); },
        createSVGAngle() { return kit.angle(); },
        createSVGPoint() { return kit.point(0, 0); },
        createSVGMatrix() { return kit.svgMatrix(1, 0, 0, 1, 0, 0); },
        createSVGRect() { return kit.rect(0, 0, 0, 0); },
        createSVGTransform() { return kit.transform(); },
        createSVGTransformFromMatrix(matrix) { return kit.transformOf(matrix); },
        getIntersectionList(rect, reference) { return elementsIn(this, rect, false, reference); },
        getEnclosureList(rect, reference) { return elementsIn(this, rect, true, reference); },
        checkIntersection(element, rect) { return elementIn(this, element, rect, false); },
        checkEnclosure(element, rect) { return elementIn(this, element, rect, true); },
        deselectAll() {
            const selection = g.getSelection();
            if (selection) selection.removeAllRanges();
        },
        // Drawing is once a frame whatever these are asked.
        suspendRedraw() { return 1; },
        unsuspendRedraw() {},
        unsuspendRedrawAll() {},
        forceRedraw() {},
    });

    function sides(rect) {
        if (rect === null || typeof rect !== 'object') throw new TypeError("The rectangle is not of type 'SVGRect'.");
        return [+rect.x, +rect.y, +rect.width, +rect.height];
    }
    function elementsIn(el, rect, enclosed, reference) {
        const [x, y, w, h] = sides(rect);
        return engine.elementsIn(el, x, y, w, h, enclosed, reference || null);
    }
    function elementIn(el, element, rect, enclosed) {
        if (!(element instanceof g.SVGElement)) throw new TypeError("parameter 1 is not of type 'SVGElement'.");
        const [x, y, w, h] = sides(rect);
        return engine.elementIn(el, x, y, w, h, enclosed, element);
    }

    // A scale and a translation kept for the page, which draws with them as it
    // likes: 1 and 0 0, for good, on an <svg> within another.
    const views = new WeakMap();
    const isOutermost = (el) => !(el.parentNode && el.parentNode.namespaceURI === SVG);
    function viewOf(el) {
        let view = views.get(el);
        if (!view) {
            view = { scale: 1, translate: kit.point(0, 0, { get readonly() { return !isOutermost(el); }, sync() {}, commit() {} }) };
            views.set(el, view);
        }
        return view;
    }
    getter(svg, 'currentTranslate', function () { return viewOf(this).translate; });
    Object.defineProperty(svg, 'currentScale', {
        get() { return isOutermost(this) ? viewOf(this).scale : 1; },
        set(v) {
            const scale = float(v);
            if (isOutermost(this)) viewOf(this).scale = scale;
        },
        enumerable: true, configurable: true,
    });
    if (!('getElementById' in svg)) {
        defineMethods(svg, {
            getElementById(id) {
                for (const el of this.querySelectorAll('[id]')) if (el.id === String(id)) return el;
                return null;
            },
        });
    }
})();
