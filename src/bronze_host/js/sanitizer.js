// The HTML Sanitizer API: Sanitizer, Element.setHTML, ShadowRoot.setHTML and
// Document.parseHTML, and what setHTMLUnsafe and parseHTMLUnsafe do with a
// `sanitizer`. The markup is parsed by host_sanitizer.cpp. See
// docs/sanitizer-api.js.
(function () {
    'use strict';

    const g = globalThis;
    const native = g.__bro_sanitizer;
    if (!native) return;

    const HTML = 'http://www.w3.org/1999/xhtml';
    const SVG = 'http://www.w3.org/2000/svg';
    const MATHML = 'http://www.w3.org/1998/Math/MathML';
    const XLINK = 'http://www.w3.org/1999/xlink';

    // ---- names ----------------------------------------------------------------

    // An element or an attribute is keyed by "namespace|name" ("|name" for none).
    const keyOf = (name, ns) => (ns || '') + '|' + name;
    const nameOf = (key) => {
        const at = key.lastIndexOf('|');
        return { name: key.slice(at + 1), namespace: at ? key.slice(0, at) : null };
    };

    function keyFrom(value, defaultNs, what) {
        if (value === null || typeof value !== 'object') return keyOf(String(value), defaultNs);
        if (value.name === undefined) throw new TypeError('Sanitizer: ' + what + ' needs a name');
        const ns = value.namespace === undefined ? defaultNs : value.namespace;
        return keyOf(String(value.name), ns === null ? null : String(ns));
    }
    const elementKey = (value) => keyFrom(value, HTML, 'an element');
    const attributeKey = (value) => keyFrom(value, null, 'an attribute');

    function keySet(list, key, what) {
        const out = new Set();
        for (const value of list) {
            const k = key(value);
            if (out.has(k)) throw new TypeError('Sanitizer: ' + what + " names '" + nameOf(k).name + "' twice");
            out.add(k);
        }
        return out;
    }

    // ---- the default configuration ----------------------------------------------

    // "name:attribute,attribute ..."
    const DEFAULT_ELEMENTS = {
        [HTML]: 'a:href,hreflang,type abbr address article aside b bdi bdo blockquote:cite body br caption cite code ' +
            'col:span colgroup:span data:value dd del:cite,datetime dfn div dl dt em figcaption figure footer h1 h2 h3 ' +
            'h4 h5 h6 head header hgroup hr html i ins:cite,datetime kbd li:value main mark menu nav ' +
            'ol:reversed,start,type p pre q rp rt ruby s samp search section small span strong sub sup table tbody ' +
            'td:colspan,headers,rowspan tfoot th:abbr,colspan,headers,rowspan,scope thead time:datetime title tr u ul ' +
            'var wbr',
        [MATHML]: 'math merror mfrac mi mmultiscripts mn ' +
            'mo:fence,form,largeop,lspace,maxsize,minsize,movablelimits,rspace,separator,stretchy,symmetric ' +
            'mover:accent mpadded:depth,height,lspace,voffset,width mphantom mprescripts mroot mrow ms ' +
            'mspace:depth,height,width msqrt mstyle msub msubsup msup mtable mtd:columnspan,rowspan mtext mtr ' +
            'munder:accentunder munderover:accent,accentunder semantics',
        [SVG]: 'circle:cx,cy,pathLength,r defs desc ellipse:cx,cy,pathLength,rx,ry foreignObject:height,width,x,y g ' +
            'line:pathLength,x1,x2,y1,y2 ' +
            'marker:markerHeight,markerUnits,markerWidth,orient,preserveAspectRatio,refX,refY,viewBox metadata ' +
            'path:d,pathLength polygon:pathLength,points polyline:pathLength,points ' +
            'rect:height,pathLength,rx,ry,width,x,y svg:height,preserveAspectRatio,viewBox,width,x,y ' +
            'text:dx,dy,lengthAdjust,rotate,textLength,x,y ' +
            'textPath:lengthAdjust,method,path,side,spacing,startOffset,textLength title ' +
            'tspan:dx,dy,lengthAdjust,rotate,textLength,x,y',
    };
    const DEFAULT_ATTRIBUTES =
        'alignment-baseline baseline-shift clip-path clip-rule color color-interpolation cursor dir direction display ' +
        'displaystyle dominant-baseline fill fill-opacity fill-rule font-family font-size font-size-adjust font-stretch ' +
        'font-style font-variant font-weight lang letter-spacing marker-end marker-mid marker-start mathbackground ' +
        'mathcolor mathsize opacity paint-order pointer-events scriptlevel shape-rendering stop-color stop-opacity ' +
        'stroke stroke-dasharray stroke-dashoffset stroke-linecap stroke-linejoin stroke-miterlimit stroke-opacity ' +
        'stroke-width text-anchor text-decoration text-overflow text-rendering title transform transform-origin ' +
        'unicode-bidi vector-effect visibility white-space word-spacing writing-mode';

    // What setHTML never lets through, whatever it is told to allow.
    const UNSAFE = new Set([
        keyOf('embed', HTML), keyOf('frame', HTML), keyOf('iframe', HTML), keyOf('object', HTML), keyOf('script', HTML),
        keyOf('script', SVG), keyOf('use', SVG),
    ]);
    const isHandler = (key) => key.startsWith('|on');

    // A configuration: `elements` a Map of key -> {attributes, removeAttributes}
    // or null, and then `removeElements` a Set; the same of the attributes.
    function defaultConfig() {
        const elements = new Map();
        for (const ns in DEFAULT_ELEMENTS) {
            for (const entry of DEFAULT_ELEMENTS[ns].split(' ')) {
                const [name, attributes] = entry.split(':');
                elements.set(keyOf(name, ns), {
                    attributes: new Set(attributes ? attributes.split(',').map((a) => keyOf(a, null)) : []),
                    removeAttributes: null,
                });
            }
        }
        return {
            elements, removeElements: null, replace: new Set(),
            attributes: new Set(DEFAULT_ATTRIBUTES.split(' ').map((a) => keyOf(a, null))), removeAttributes: null,
            comments: false, dataAttributes: false,
        };
    }

    // `open`: what the dictionary does not say about comments and data-*
    // attributes is that they stay.
    function configFrom(init, open) {
        if (init === null || (typeof init !== 'object' && typeof init !== 'function')) {
            throw new TypeError('Sanitizer: the configuration is not an object');
        }
        if (init.elements !== undefined && init.removeElements !== undefined) {
            throw new TypeError('Sanitizer: elements and removeElements exclude each other');
        }
        if (init.attributes !== undefined && init.removeAttributes !== undefined) {
            throw new TypeError('Sanitizer: attributes and removeAttributes exclude each other');
        }
        const allowList = init.attributes !== undefined;
        if (!allowList && init.dataAttributes !== undefined) {
            throw new TypeError('Sanitizer: dataAttributes needs attributes');
        }
        const config = {
            elements: null, removeElements: null, replace: new Set(), attributes: null, removeAttributes: null,
            comments: init.comments === undefined ? open : Boolean(init.comments),
            dataAttributes: allowList && (init.dataAttributes === undefined ? open : Boolean(init.dataAttributes)),
        };
        if (allowList) config.attributes = keySet(init.attributes, attributeKey, 'attributes');
        else config.removeAttributes = keySet(init.removeAttributes || [], attributeKey, 'removeAttributes');
        if (init.elements !== undefined) {
            config.elements = new Map();
            for (const value of init.elements) {
                const key = elementKey(value);
                if (config.elements.has(key)) throw new TypeError("Sanitizer: elements names '" + nameOf(key).name + "' twice");
                config.elements.set(key, elementRule(config, value));
            }
        } else {
            config.removeElements = keySet(init.removeElements || [], elementKey, 'removeElements');
        }
        if (init.replaceWithChildrenElements !== undefined) {
            config.replace = keySet(init.replaceWithChildrenElements, elementKey, 'replaceWithChildrenElements');
        }
        for (const key of config.replace) {
            if (key === keyOf('html', HTML)) throw new TypeError('Sanitizer: <html> cannot be replaced with its children');
            if ((config.elements && config.elements.has(key)) || (config.removeElements && config.removeElements.has(key))) {
                throw new TypeError("Sanitizer: '" + nameOf(key).name + "' is in two lists");
            }
        }
        return config;
    }

    // What an allowed element says of its own attributes.
    function elementRule(config, value) {
        const rule = { attributes: null, removeAttributes: null };
        if (value === null || typeof value !== 'object') return rule;
        if (value.attributes !== undefined) rule.attributes = keySet(value.attributes, attributeKey, 'attributes');
        if (value.removeAttributes !== undefined) {
            rule.removeAttributes = keySet(value.removeAttributes, attributeKey, 'removeAttributes');
        }
        if (!config.attributes && rule.attributes && rule.removeAttributes) {
            throw new TypeError('Sanitizer: attributes and removeAttributes of an element exclude each other');
        }
        return rule;
    }

    // ---- Sanitizer --------------------------------------------------------------

    const listed = (set) => [...set].sort().map(nameOf);
    // Adds or deletes; whether that changed the set.
    const add = (set, key) => !set.has(key) && Boolean(set.add(key));

    const configs = new WeakMap();

    class Sanitizer {
        #config;
        constructor(configuration = 'default') {
            if (typeof configuration === 'string') {
                if (configuration !== 'default') throw new TypeError("Sanitizer: '" + configuration + "' is no preset");
                this.#config = defaultConfig();
            } else {
                this.#config = configFrom(configuration, true);
            }
            configs.set(this, this.#config);
        }
        get() {
            const c = this.#config;
            const out = {};
            if (c.elements) {
                out.elements = [...c.elements.keys()].sort().map((key) => {
                    const element = nameOf(key), rule = c.elements.get(key);
                    if (rule.attributes) element.attributes = listed(rule.attributes);
                    if (rule.removeAttributes) element.removeAttributes = listed(rule.removeAttributes);
                    return element;
                });
            } else {
                out.removeElements = listed(c.removeElements);
            }
            out.replaceWithChildrenElements = listed(c.replace);
            if (c.attributes) {
                out.attributes = listed(c.attributes);
                out.dataAttributes = c.dataAttributes;
            } else {
                out.removeAttributes = listed(c.removeAttributes);
            }
            out.comments = c.comments;
            return out;
        }
        allowElement(element) {
            const c = this.#config, key = elementKey(element);
            const replaced = c.replace.delete(key);
            if (!c.elements) {
                if (element !== null && typeof element === 'object' &&
                    (element.attributes !== undefined || element.removeAttributes !== undefined)) return replaced;
                return c.removeElements.delete(key) || replaced;
            }
            const rule = elementRule(c, element), was = c.elements.get(key);
            c.elements.set(key, rule);
            const same = (a, b) => (a ? a.size : -1) === (b ? b.size : -1) && (!a || [...a].every((k) => b.has(k)));
            return replaced || !was || !same(was.attributes, rule.attributes) ||
                !same(was.removeAttributes, rule.removeAttributes);
        }
        removeElement(element) {
            const c = this.#config, key = elementKey(element);
            const replaced = c.replace.delete(key);
            return (c.elements ? c.elements.delete(key) : add(c.removeElements, key)) || replaced;
        }
        replaceElementWithChildren(element) {
            const c = this.#config, key = elementKey(element);
            if (key === keyOf('html', HTML)) return false;
            if (c.elements) c.elements.delete(key);
            else c.removeElements.delete(key);
            return add(c.replace, key);
        }
        allowAttribute(attribute) {
            const c = this.#config, key = attributeKey(attribute);
            return c.attributes ? add(c.attributes, key) : c.removeAttributes.delete(key);
        }
        removeAttribute(attribute) {
            const c = this.#config, key = attributeKey(attribute);
            let changed = c.attributes ? c.attributes.delete(key) : add(c.removeAttributes, key);
            if (c.elements) {
                for (const rule of c.elements.values()) {
                    if (rule.attributes && rule.attributes.delete(key)) changed = true;
                }
            }
            return changed;
        }
        setComments(allow) {
            const was = this.#config.comments;
            return (this.#config.comments = Boolean(allow)) !== was;
        }
        setDataAttributes(allow) {
            if (!this.#config.attributes) return false;
            const was = this.#config.dataAttributes;
            return (this.#config.dataAttributes = Boolean(allow)) !== was;
        }
        removeUnsafe() {
            const c = this.#config;
            let changed = false;
            for (const key of UNSAFE) {
                const { name, namespace } = nameOf(key);
                if (this.removeElement({ name, namespace })) changed = true;
            }
            const handlers = new Set();
            if (c.attributes) {
                for (const key of c.attributes) if (isHandler(key)) handlers.add(key);
            } else {
                for (const proto of [g.HTMLElement.prototype, g.HTMLBodyElement.prototype]) {
                    for (const name in proto) if (name.startsWith('on')) handlers.add(keyOf(name, null));
                }
            }
            if (c.elements) {
                for (const rule of c.elements.values()) {
                    if (rule.attributes) for (const key of rule.attributes) if (isHandler(key)) handlers.add(key);
                }
            }
            for (const key of handlers) if (this.removeAttribute(nameOf(key))) changed = true;
            return changed;
        }
        get [Symbol.toStringTag]() { return 'Sanitizer'; }
    }

    // ---- sanitizing ---------------------------------------------------------------

    // A URL that is script: leading controls and spaces, and tabs and line ends
    // anywhere, do not count.
    const isScriptUrl = (value) => /^[\0- ]*javascript:/i.test(value.replace(/[\t\n\r]/g, ''));

    const URL_ATTRIBUTES = new Set([
        keyOf('a', HTML) + ' |href', keyOf('area', HTML) + ' |href', keyOf('base', HTML) + ' |href',
        keyOf('button', HTML) + ' |formaction', keyOf('form', HTML) + ' |action', keyOf('input', HTML) + ' |formaction',
        keyOf('a', SVG) + ' |href', keyOf('a', SVG) + ' ' + keyOf('href', XLINK),
    ]);
    const ANIMATES = new Set(['animate', 'animateTransform', 'set'].map((name) => keyOf(name, SVG)));

    function keepsAttribute(config, rule, key) {
        const data = key.startsWith('|data-');
        if (rule && rule.removeAttributes && rule.removeAttributes.has(key)) return false;
        if (config.attributes) {
            return config.attributes.has(key) || Boolean(rule && rule.attributes && rule.attributes.has(key)) ||
                (config.dataAttributes && data);
        }
        if (rule && rule.attributes) return rule.attributes.has(key);
        return !config.removeAttributes.has(key);
    }

    function sanitizeAttributes(el, elKey, config, safe) {
        const rule = config.elements ? config.elements.get(elKey) : null;
        for (const attr of Array.from(el.attributes)) {
            const key = keyOf(attr.localName, attr.namespaceURI);
            let keep = keepsAttribute(config, rule, key);
            if (keep && safe) {
                if (isHandler(key)) keep = false;
                else if (URL_ATTRIBUTES.has(elKey + ' ' + key) && isScriptUrl(attr.value)) keep = false;
                else if (elKey.startsWith(MATHML + '|') && attr.localName === 'href' && isScriptUrl(attr.value)) keep = false;
                else if (ANIMATES.has(elKey) && key === '|attributeName' && /^(xlink:)?href$/.test(attr.value)) keep = false;
            }
            if (!keep) {
                if (attr.namespaceURI) el.removeAttributeNS(attr.namespaceURI, attr.localName);
                else el.removeAttribute(attr.name);
            }
        }
    }

    // Everything below `parent`, template contents and the shadow roots the
    // markup made among it.
    function sanitizeChildren(parent, config, safe) {
        for (const child of Array.from(parent.childNodes)) {
            const type = child.nodeType;
            if (type === 3 || type === 4 || type === 10) continue;
            if (type === 8) {
                if (!config.comments) child.remove();
                continue;
            }
            if (type !== 1) {
                child.remove();
                continue;
            }
            const key = keyOf(child.localName, child.namespaceURI);
            if (safe && UNSAFE.has(key)) {
                child.remove();
                continue;
            }
            if (config.replace.has(key)) {
                sanitizeChildren(child, config, safe);
                child.replaceWith(...Array.from(child.childNodes));
                continue;
            }
            if (config.elements ? !config.elements.has(key) : config.removeElements.has(key)) {
                child.remove();
                continue;
            }
            if (child.localName === 'template' && child.content) sanitizeChildren(child.content, config, safe);
            const root = native.shadowRoot(child);
            if (root) sanitizeChildren(root, config, safe);
            sanitizeAttributes(child, key, config, safe);
            sanitizeChildren(child, config, safe);
        }
    }

    // The configuration of the `sanitizer` option. Without one the safe methods
    // use the default, and the others nothing.
    function configOption(options, safe) {
        const given = options === undefined || options === null ? undefined : options.sanitizer;
        if (given instanceof Sanitizer) return configs.get(given);
        if (given === undefined) return safe ? defaultConfig() : null;
        if (typeof given === 'string') {
            if (given !== 'default') throw new TypeError("setHTML: '" + given + "' is no preset of Sanitizer");
            return defaultConfig();
        }
        return configFrom(given, !safe);
    }

    function setHtml(target, html, options, safe) {
        const config = configOption(options, safe);
        const context = target instanceof g.ShadowRoot ? target.host : target;
        if (safe && context.localName === 'script' && (context.namespaceURI === HTML || context.namespaceURI === SVG)) return;
        const holder = native.fragment(target, html);
        const from = holder.localName === 'template' && holder.content ? holder.content : holder;
        if (config) sanitizeChildren(from, config, safe);
        const to = target.localName === 'template' && target.content ? target.content : target;
        to.replaceChildren(...Array.from(from.childNodes));
    }

    function parseDocument(html, options, safe) {
        const config = configOption(options, safe);
        const doc = native.document(html);
        if (config) sanitizeChildren(doc, config, safe);
        return doc;
    }

    function needs(args, name) {
        if (args.length < 1) throw new TypeError(name + ': 1 argument required, but only 0 present');
    }
    function method(target, name, fn) {
        Object.defineProperty(target, name, { value: fn, writable: true, enumerable: true, configurable: true });
    }

    method(g.Element.prototype, 'setHTML', function setHTML(html, options) {
        needs(arguments, 'setHTML');
        if (!(this instanceof g.Element)) throw new TypeError('setHTML: receiver is not an Element');
        setHtml(this, String(html), options, true);
    });
    method(g.ShadowRoot.prototype, 'setHTML', function setHTML(html, options) {
        needs(arguments, 'setHTML');
        if (!(this instanceof g.ShadowRoot)) throw new TypeError('setHTML: receiver is not a ShadowRoot');
        setHtml(this, String(html), options, true);
    });
    method(g.Document, 'parseHTML', function parseHTML(html, options) {
        needs(arguments, 'parseHTML');
        return parseDocument(String(html), options, true);
    });

    // setHTMLUnsafe's and parseHTMLUnsafe's (host_sanitizer.cpp).
    g.__bro_set_html = (target, html, options) =>
        target ? setHtml(target, html, options, false) : parseDocument(html, options, false);
    g.Sanitizer = Sanitizer;
})();
