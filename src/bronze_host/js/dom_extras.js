// The CSS Custom Highlight API (Highlight, HighlightRegistry, CSS.highlights),
// AbstractRange and StaticRange, caretPositionFromPoint and
// caretRangeFromPoint, EyeDropper and Document.parseHTMLUnsafe, over
// `__bro_dom_extras` (host_dom_extras.cpp).
//
// The highlights the painter sees are the host's: a Highlight here keeps its
// ranges in the order they were added, and tells the host's of each one.
(function () {
    'use strict';

    const g = globalThis;
    const host = __bro_dom_extras;

    function domException(message, name) {
        return typeof g.DOMException === 'function' ? new g.DOMException(message, name) : new Error(message);
    }
    function def(target, name, fn) {
        Object.defineProperty(target, name, { value: fn, writable: true, configurable: true, enumerable: true });
    }
    function hidden(target, name, value) {
        Object.defineProperty(target, name, { value: value, writable: true, configurable: true, enumerable: false });
    }
    // WebIDL `unsigned long`.
    function ulong(v) { return Number(v) >>> 0; }

    // ---- AbstractRange, StaticRange ----------------------------------------

    class AbstractRange {
        constructor() { throw new TypeError('Illegal constructor'); }
        get startContainer() { return this._startContainer; }
        get startOffset() { return this._startOffset; }
        get endContainer() { return this._endContainer; }
        get endOffset() { return this._endOffset; }
        get collapsed() {
            return this._startContainer === this._endContainer && this._startOffset === this._endOffset;
        }
    }
    if (g.Range && g.Range.prototype) Object.setPrototypeOf(g.Range.prototype, AbstractRange.prototype);

    function boundary(init, name) {
        const node = init[name];
        const what = "Failed to construct 'StaticRange': ";
        if (node === undefined) throw new TypeError(what + "Failed to read the '" + name + "' property from 'StaticRangeInit': Required member is undefined.");
        if (!node || typeof node !== 'object' || typeof node.nodeType !== 'number')
            throw new TypeError(what + "Failed to read the '" + name + "' property from 'StaticRangeInit': Failed to convert value to 'Node'.");
        if (node.nodeType === 10 || node.nodeType === 2)
            throw domException(what + 'Neither startContainer nor endContainer can be a DocumentType or Attribute node.', 'InvalidNodeTypeError');
        return node;
    }
    function offsetOf(init, name) {
        if (init[name] === undefined)
            throw new TypeError("Failed to construct 'StaticRange': Failed to read the '" + name + "' property from 'StaticRangeInit': Required member is undefined.");
        return ulong(init[name]);
    }

    // `new StaticRange(init)` runs no AbstractRange constructor: that one is
    // illegal to call.
    const StaticRange = function StaticRange(init) {
        if (!new.target) throw new TypeError("Failed to construct 'StaticRange': Please use the 'new' operator.");
        if (init === null || (typeof init !== 'object' && typeof init !== 'function'))
            throw new TypeError("Failed to construct 'StaticRange': The provided value is not of type 'StaticRangeInit'.");
        hidden(this, '_startContainer', boundary(init, 'startContainer'));
        hidden(this, '_startOffset', offsetOf(init, 'startOffset'));
        hidden(this, '_endContainer', boundary(init, 'endContainer'));
        hidden(this, '_endOffset', offsetOf(init, 'endOffset'));
    };
    Object.setPrototypeOf(StaticRange, AbstractRange);
    Object.setPrototypeOf(StaticRange.prototype, AbstractRange.prototype);

    // ---- Highlight ------------------------------------------------------------

    // A boundary point as the host takes it. A document is no node of the
    // host's tree: a point in it is one at an edge of its element.
    function hostPoint(node, offset) {
        if (node.nodeType !== 9) return [node, offset];
        const root = node.documentElement;
        if (!root) return [null, 0];
        const at = Array.from(node.childNodes).indexOf(root);
        return offset <= at ? [root, 0] : [root, root.childNodes.length];
    }

    function hostAdd(handle, range) {
        if (range instanceof StaticRange) {
            const [start, startOffset] = hostPoint(range._startContainer, range._startOffset);
            const [end, endOffset] = hostPoint(range._endContainer, range._endOffset);
            return host.addStatic(handle, start, startOffset, end, endOffset);
        }
        return host.addRange(handle, range);
    }

    const HIGHLIGHT_TYPES = ['highlight', 'spelling-error', 'grammar-error'];

    function addTo(h, range, action) {
        if (h._ranges.has(range)) return;
        const key = range !== null && typeof range === 'object' ? hostAdd(h._handle, range) : 0;
        if (!key) throw new TypeError(action + ": parameter 1 is not of type 'AbstractRange'.");
        h._ranges.set(range, key);
    }

    class Highlight {
        constructor(...initialRanges) {
            hidden(this, '_handle', host.newHighlight());
            hidden(this, '_ranges', new Map());
            hidden(this, '_type', 'highlight');
            hidden(this, '_priority', 0);
            for (const r of initialRanges) addTo(this, r, "Failed to construct 'Highlight'");
        }
        get priority() { return this._priority; }
        set priority(v) {
            this._priority = Number(v) | 0;
            host.setPriority(this._handle, this._priority);
        }
        get type() { return this._type; }
        set type(v) {
            v = String(v);
            if (!HIGHLIGHT_TYPES.includes(v)) return;
            this._type = v;
            host.setType(this._handle, v);
        }
        get size() { return this._ranges.size; }
        has(range) { return this._ranges.has(range); }
        add(range) {
            addTo(this, range, "Failed to execute 'add' on 'Highlight'");
            return this;
        }
        delete(range) {
            const key = this._ranges.get(range);
            if (key === undefined) return false;
            this._ranges.delete(range);
            host.removeRange(this._handle, key);
            return true;
        }
        clear() {
            this._ranges.clear();
            host.clearRanges(this._handle);
        }
        forEach(callback, thisArg) {
            if (typeof callback !== 'function') throw new TypeError("Failed to execute 'forEach' on 'Highlight': parameter 1 is not of type 'Function'.");
            for (const r of this._ranges.keys()) callback.call(thisArg, r, r, this);
        }
        keys() { return this._ranges.keys(); }
        values() { return this._ranges.keys(); }
        *entries() { for (const r of this._ranges.keys()) yield [r, r]; }
        [Symbol.iterator]() { return this._ranges.keys(); }
    }

    // ---- HighlightRegistry -------------------------------------------------------

    // The names given to highlights in the running document. A page load brings
    // a document with no highlights: what the last one named goes then.
    const named = new Map();
    function current() {
        if (named.size && !host.hasRegistry()) named.clear();
        return named;
    }

    class HighlightRegistry {
        constructor() { throw new TypeError('Illegal constructor'); }
        get size() { return current().size; }
        get(name) { return current().get(String(name)); }
        has(name) { return current().has(String(name)); }
        set(name, highlight) {
            if (!(highlight instanceof Highlight))
                throw new TypeError("Failed to execute 'set' on 'HighlightRegistry': parameter 2 is not of type 'Highlight'.");
            name = String(name);
            current();
            host.register(name, highlight._handle);
            named.set(name, highlight);
            return this;
        }
        delete(name) {
            name = String(name);
            if (!current().delete(name)) return false;
            host.unregister(name);
            return true;
        }
        clear() {
            named.clear();
            host.clearRegistry();
        }
        forEach(callback, thisArg) {
            if (typeof callback !== 'function') throw new TypeError("Failed to execute 'forEach' on 'HighlightRegistry': parameter 1 is not of type 'Function'.");
            for (const [name, h] of current()) callback.call(thisArg, h, name, this);
        }
        keys() { return current().keys(); }
        values() { return current().values(); }
        entries() { return current().entries(); }
        [Symbol.iterator]() { return current().entries(); }
    }

    if (g.CSS) {
        const registry = Object.create(HighlightRegistry.prototype);
        Object.defineProperty(g.CSS, 'highlights', { get() { return registry; }, configurable: true, enumerable: true });
    }

    // ---- the caret at a point ----------------------------------------------------

    class CaretPosition {
        constructor() { throw new TypeError('Illegal constructor'); }
        get offsetNode() { return this._node; }
        get offset() { return this._offset; }
        // The caret's rectangle; null for one in a text field.
        getClientRect() {
            if (this._control) return null;
            const range = g.document.createRange();
            range.setStart(this._node, this._offset);
            range.collapse(true);
            return range.getBoundingClientRect();
        }
    }

    // The position under (x, y), {node, offset, control}, moved out to beside
    // the host of every shadow tree not in `shadowRoots`. Coordinates outside
    // the viewport, or a document that is not on screen, have none.
    function caretAt(doc, x, y, shadowRoots) {
        if (doc !== g.document) return null;
        const hit = host.caretFromPoint(x, y);
        if (!hit) return null;
        for (;;) {
            const root = hit.node.getRootNode();
            if (!root || !g.ShadowRoot || !(root instanceof g.ShadowRoot) || shadowRoots.includes(root)) return hit;
            const parent = root.host && root.host.parentNode;
            if (!parent) return null;
            hit.offset = Array.from(parent.childNodes).indexOf(root.host);
            hit.node = parent;
            hit.control = false;
        }
    }

    function coordinate(v, method) {
        v = Number(v);
        if (!Number.isFinite(v)) throw new TypeError("Failed to execute '" + method + "' on 'Document': The provided double value is non-finite.");
        return v;
    }

    const docProto = g.Document && g.Document.prototype;
    for (const d of [docProto, g.document]) {
        if (!d) continue;
        def(d, 'caretPositionFromPoint', function caretPositionFromPoint(x, y, options) {
            x = coordinate(x, 'caretPositionFromPoint');
            y = coordinate(y, 'caretPositionFromPoint');
            const roots = options && options.shadowRoots ? Array.from(options.shadowRoots) : [];
            const hit = caretAt(this, x, y, roots);
            if (!hit) return null;
            const p = Object.create(CaretPosition.prototype);
            hidden(p, '_node', hit.node);
            hidden(p, '_offset', hit.offset);
            hidden(p, '_control', hit.control);
            return p;
        });
        def(d, 'caretRangeFromPoint', function caretRangeFromPoint(x, y) {
            const hit = caretAt(this, coordinate(x === undefined ? 0 : x, 'caretRangeFromPoint'),
                                coordinate(y === undefined ? 0 : y, 'caretRangeFromPoint'), []);
            if (!hit) return null;
            // A range has no boundary inside a text field: it stands before it.
            if (hit.control) {
                const parent = hit.node.parentNode;
                hit.offset = Array.from(parent.childNodes).indexOf(hit.node);
                hit.node = parent;
            }
            const range = this.createRange();
            range.setStart(hit.node, hit.offset);
            range.collapse(true);
            return range;
        });
    }

    // ---- Document.parseHTMLUnsafe --------------------------------------------------

    if (g.Document) {
        def(g.Document, 'parseHTMLUnsafe', function parseHTMLUnsafe(html, options) {
            if (arguments.length < 1) throw new TypeError("Failed to execute 'parseHTMLUnsafe' on 'Document': 1 argument required, but only 0 present.");
            return host.parseHTMLUnsafe(html, options);
        });
    }

    // ---- EyeDropper ------------------------------------------------------------------

    // Picks from this window: the pointer becomes a crosshair, the next press
    // chooses the pixel under it (and reaches nothing in the page), and Escape
    // or the signal gives up.
    // `picking` is the root element of the page that is picking, or null: a
    // reload ends a pick, listeners and all, by replacing the page.
    let picking = null;
    const POINTER = ['pointerdown', 'mousedown', 'pointerup', 'mouseup', 'click', 'dblclick', 'auxclick', 'contextmenu'];

    function pick(signal) {
        return new Promise((resolve, reject) => {
            const w = g.window || g;
            const doc = g.document;
            let crosshair = null;
            picking = doc.documentElement;
            if (typeof g.CSSStyleSheet === 'function') {
                crosshair = new g.CSSStyleSheet();
                crosshair.replaceSync('* { cursor: crosshair !important; }');
                doc.adoptedStyleSheets = [...doc.adoptedStyleSheets, crosshair];
            }

            const stop = () => {
                picking = null;
                if (crosshair) doc.adoptedStyleSheets = [...doc.adoptedStyleSheets].filter((s) => s !== crosshair);
                w.removeEventListener('keydown', onKey, true);
                if (signal) signal.removeEventListener('abort', onAbort);
                // The click that follows the release that chose is dispatched
                // with it, and is swallowed too.
                g.setTimeout(() => { for (const t of POINTER) w.removeEventListener(t, onPointer, true); }, 0);
            };
            let done = false;
            const finish = (settle, value) => {
                if (done) return;
                done = true;
                stop();
                settle(value);
            };
            const swallow = (e) => { e.preventDefault(); e.stopImmediatePropagation(); };
            const onPointer = (e) => {
                swallow(e);
                if (done || (e.type !== 'mouseup' && e.type !== 'click') || e.button !== 0) return;
                const { clientX, clientY } = e;
                const rgb = host.pixel(clientX, clientY);
                if (rgb === null) finish(reject, domException('The colour could not be read.', 'OperationError'));
                else finish(resolve, { sRGBHex: '#' + rgb.toString(16).padStart(6, '0') });
            };
            const onKey = (e) => {
                if (e.key !== 'Escape') return;
                swallow(e);
                finish(reject, domException('The user canceled the selection.', 'AbortError'));
            };
            const onAbort = () => finish(reject, signal.reason === undefined ? domException('The operation was aborted.', 'AbortError') : signal.reason);

            for (const t of POINTER) w.addEventListener(t, onPointer, true);
            w.addEventListener('keydown', onKey, true);
            if (signal) signal.addEventListener('abort', onAbort);
        });
    }

    class EyeDropper {
        open(options) {
            const signal = options && options.signal !== undefined ? options.signal : null;
            if (options && options.signal !== undefined && (signal === null || typeof signal.addEventListener !== 'function'))
                return Promise.reject(new TypeError("Failed to execute 'open' on 'EyeDropper': member signal is not of type AbortSignal."));
            if (signal && signal.aborted)
                return Promise.reject(signal.reason === undefined ? domException('The operation was aborted.', 'AbortError') : signal.reason);
            if (picking && picking === g.document.documentElement) return Promise.reject(domException('EyeDropper is already open.', 'InvalidStateError'));
            return pick(signal);
        }
    }

    g.AbstractRange = AbstractRange;
    g.StaticRange = StaticRange;
    g.Highlight = Highlight;
    g.HighlightRegistry = HighlightRegistry;
    g.CaretPosition = CaretPosition;
    g.EyeDropper = EyeDropper;
})();
