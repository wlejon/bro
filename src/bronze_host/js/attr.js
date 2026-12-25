// Attr and NamedNodeMap, as JavaScript over the element's attribute methods:
// element.attributes (a live NamedNodeMap: index and name access, item,
// getNamedItem(NS), setNamedItem(NS), removeNamedItem(NS), iteration),
// getAttributeNode(NS) / setAttributeNode(NS) / removeAttributeNode, and
// document.createAttribute(NS). An Attr is one object per attribute of an
// element for as long as the attribute exists (attributes[0] ===
// getAttributeNode(name)); its value, nodeValue and textContent read and write
// the attribute; ownerElement is its element, or null for one created by
// createAttribute or removed.
//
// An attribute is known by its namespace and local name, as in the DOM: an
// element may have two of one qualified name.
(function () {
    'use strict';

    const g = globalThis;
    const ElementProto = g.Element && g.Element.prototype;
    if (!ElementProto) return;
    const hasAttr = ElementProto.hasAttribute;
    const getAttrNS = ElementProto.getAttributeNS;
    const hasAttrNS = ElementProto.hasAttributeNS;
    const removeAttrNS = ElementProto.removeAttributeNS;

    // What the host leaves for this file (host_element_attrs_ns.cpp).
    const entriesOf = ElementProto.__attributeEntries;
    const setEntry = ElementProto.__setAttributeEntry;
    const checkName = ElementProto.__checkAttributeName;
    delete ElementProto.__attributeEntries;
    delete ElementProto.__setAttributeEntry;
    delete ElementProto.__checkAttributeName;

    function domException(message, name) {
        return typeof g.DOMException === 'function' ? new g.DOMException(message, name) : new Error(message);
    }

    const localOf = (ns, name) => (ns === null ? name : name.slice(name.indexOf(':') + 1));
    const keyOf = (ns, local) => (ns === null ? local : ns + '\n' + local);
    const nsArg = (ns) => (ns === null || ns === undefined || ns === '' ? null : String(ns));

    // element -> Map(keyOf(namespace, local name) -> Attr)
    const nodes = new WeakMap();

    // The element `a` is an attribute of, or null: one that went by a way
    // this file does not see (`el.hidden = false`) is let go of here.
    function ownerOf(a) {
        const el = a._owner;
        if (el === null || hasAttrNS.call(el, a._ns, a._local)) return el;
        release(a);
        return null;
    }

    function release(a) {
        const m = nodes.get(a._owner);
        const key = keyOf(a._ns, a._local);
        if (m && m.get(key) === a) m.delete(key);
        a._owner = null;
    }

    class Attr {
        constructor() { throw new TypeError('Illegal constructor'); }
        get nodeType() { return 2; }
        get nodeName() { return this._name; }
        get name() { return this._name; }
        get localName() { return this._local; }
        get prefix() { return this._name.length > this._local.length ? this._name.slice(0, -this._local.length - 1) : null; }
        get namespaceURI() { return this._ns; }
        get ownerElement() { return ownerOf(this); }
        get ownerDocument() {
            const el = ownerOf(this);
            return el ? el.ownerDocument : this._doc;
        }
        get specified() { return true; }
        get value() {
            const el = ownerOf(this);
            if (el) this._value = getAttrNS.call(el, this._ns, this._local);
            return this._value;
        }
        set value(v) {
            v = String(v);
            const el = ownerOf(this);
            this._value = v;
            if (el) setEntry.call(el, this._ns, this._name, v, false);
        }
        get nodeValue() { return this.value; }
        set nodeValue(v) { this.value = v === null ? '' : v; }
        get textContent() { return this.value; }
        set textContent(v) { this.value = v === null ? '' : v; }
        get parentNode() { return null; }
        get parentElement() { return null; }
        get childNodes() { return []; }
        get firstChild() { return null; }
        get lastChild() { return null; }
        get previousSibling() { return null; }
        get nextSibling() { return null; }
        get isConnected() {
            const el = ownerOf(this);
            return el !== null && el.isConnected;
        }
        hasChildNodes() { return false; }
        cloneNode() { return makeAttr(null, this._ns, this._name, this.value, this.ownerDocument); }
        isEqualNode(o) { return !!o && o.nodeType === 2 && o.localName === this._local && o.namespaceURI === this._ns && o.value === this.value; }
        isSameNode(o) { return o === this; }
        getRootNode() { return this; }
        contains(o) { return o === this; }
        lookupNamespaceURI() { return null; }
    }

    if (g.Node && g.Node.prototype) Object.setPrototypeOf(Attr.prototype, g.Node.prototype);

    function makeAttr(owner, ns, name, value, doc) {
        const a = Object.create(Attr.prototype);
        a._owner = owner;
        a._ns = ns;
        a._name = name;
        a._local = localOf(ns, name);
        a._value = value;
        a._doc = doc || (owner ? owner.ownerDocument : null);
        return a;
    }

    function nodesOf(el) {
        let m = nodes.get(el);
        if (!m) nodes.set(el, m = new Map());
        return m;
    }

    // The Attr of an attribute `el` has.
    function attrFor(el, ns, name) {
        const m = nodesOf(el);
        const local = localOf(ns, name);
        const key = keyOf(ns, local);
        let a = m.get(key);
        // (One of the same name that is gone, and another come since, is that
        // Attr still: nobody could have seen it without its owner.)
        if (!a) m.set(key, a = makeAttr(el, ns, name, getAttrNS.call(el, ns, local), null));
        else a._name = name;
        return a;
    }

    // The first attribute of this qualified name.
    function getNode(el, name) {
        name = String(name);
        if (!hasAttr.call(el, name)) return null;
        if (el.namespaceURI === 'http://www.w3.org/1999/xhtml' && el.ownerDocument.contentType === 'text/html')
            name = name.replace(/[A-Z]+/g, (s) => s.toLowerCase());
        const e = entriesOf.call(el);
        for (let i = 0; i < e.length; i += 2) if (e[i + 1] === name) return attrFor(el, e[i], name);
        return null;
    }

    function getNodeNS(el, ns, local) {
        ns = nsArg(ns);
        local = String(local);
        if (!hasAttrNS.call(el, ns, local)) return null;
        const e = entriesOf.call(el);
        for (let i = 0; i < e.length; i += 2)
            if (e[i] === ns && localOf(ns, e[i + 1]) === local) return attrFor(el, ns, e[i + 1]);
        return null;
    }

    function setNode(el, attr) {
        if (!(attr instanceof Attr)) throw new TypeError("Failed to execute 'setAttributeNode' on 'Element': parameter 1 is not of type 'Attr'.");
        const owner = ownerOf(attr);
        if (owner === el) return attr;
        if (owner)
            throw domException("Failed to execute 'setAttributeNode' on 'Element': The node provided is an attribute node that is already an attribute of another Element; attribute nodes must be explicitly cloned.", 'InUseAttributeError');
        const old = getNodeNS(el, attr._ns, attr._local);
        if (old) {
            old._value = old.value;
            release(old);
        }
        attr._owner = el;
        nodesOf(el).set(keyOf(attr._ns, attr._local), attr);
        setEntry.call(el, attr._ns, attr._name, attr._value, true);
        return old;
    }

    function removeNode(el, attr) {
        if (!(attr instanceof Attr)) throw new TypeError("Failed to execute 'removeAttributeNode' on 'Element': parameter 1 is not of type 'Attr'.");
        if (ownerOf(attr) !== el)
            throw domException("Failed to execute 'removeAttributeNode' on 'Element': The node provided is owned by another element.", 'NotFoundError');
        attr._value = attr.value;
        release(attr);
        removeAttrNS.call(el, attr._ns, attr._local);
        return attr;
    }

    class NamedNodeMap {
        constructor() { throw new TypeError('Illegal constructor'); }
        get length() { return entriesOf.call(elementOf(this)).length / 2; }
        item(i) {
            const el = elementOf(this);
            const e = entriesOf.call(el);
            const at = (Number(i) >>> 0) * 2;
            return at < e.length ? attrFor(el, e[at], e[at + 1]) : null;
        }
        getNamedItem(name) { return getNode(elementOf(this), name); }
        getNamedItemNS(ns, local) { return getNodeNS(elementOf(this), ns, local); }
        setNamedItem(attr) { return setNode(elementOf(this), attr); }
        setNamedItemNS(attr) { return setNode(elementOf(this), attr); }
        removeNamedItem(name) {
            const el = elementOf(this);
            const a = getNode(el, name);
            if (!a) throw domException("Failed to execute 'removeNamedItem' on 'NamedNodeMap': No item with name '" + name + "' was found.", 'NotFoundError');
            return removeNode(el, a);
        }
        removeNamedItemNS(ns, local) {
            const el = elementOf(this);
            const a = getNodeNS(el, ns, local);
            if (!a) throw domException("Failed to execute 'removeNamedItemNS' on 'NamedNodeMap': No item with namespace '" + ns + "' and local name '" + local + "' was found.", 'NotFoundError');
            return removeNode(el, a);
        }
        *[Symbol.iterator]() {
            for (let i = 0; i < this.length; i++) yield this.item(i);
        }
    }

    const maps = new WeakMap();
    // A map (the proxy a page holds, and its target) -> its element.
    const elements = new WeakMap();
    function elementOf(map) {
        const el = elements.get(map);
        if (!el) throw new TypeError('Illegal invocation');
        return el;
    }

    const isIndex = (key) => typeof key === 'string' && /^(0|[1-9]\d*)$/.test(key);

    // Whether an attribute of this name is a property of the map: an HTML
    // element's in an HTML document has to be without uppercase letters.
    function namesProperty(el, name) {
        return !/[A-Z]/.test(name) || el.namespaceURI !== 'http://www.w3.org/1999/xhtml' ||
            el.ownerDocument.contentType !== 'text/html';
    }

    // The attribute `key` names on the map `t` of `el`, or null: a member of
    // NamedNodeMap and a property the page set come first.
    function namedAttr(t, el, key) {
        if (typeof key !== 'string' || key in t || !hasAttr.call(el, key) || !namesProperty(el, key)) return null;
        return getNode(el, key);
    }

    function mapFor(el) {
        let m = maps.get(el);
        if (m) return m;
        const target = Object.create(NamedNodeMap.prototype);
        elements.set(target, el);
        m = new Proxy(target, {
            get(t, key, receiver) {
                if (isIndex(key)) return t.item(Number(key)) || undefined;
                return namedAttr(t, el, key) || Reflect.get(t, key, receiver);
            },
            has(t, key) {
                if (isIndex(key)) return Number(key) < t.length;
                return namedAttr(t, el, key) !== null || Reflect.has(t, key);
            },
            deleteProperty(t, key) {
                if (isIndex(key)) return Number(key) >= t.length;
                return namedAttr(t, el, key) === null && Reflect.deleteProperty(t, key);
            },
            ownKeys(t) {
                const names = entriesOf.call(el).filter((_, i) => i % 2 === 1);
                const shown = names.filter((n) => !isIndex(n) && !(n in t) && namesProperty(el, n));
                return [...names.keys()].map(String).concat([...new Set(shown)], Reflect.ownKeys(t));
            },
            getOwnPropertyDescriptor(t, key) {
                if (isIndex(key)) {
                    const value = t.item(Number(key));
                    return value ? { value, writable: false, enumerable: true, configurable: true } : undefined;
                }
                const value = namedAttr(t, el, key);
                if (value) return { value, writable: false, enumerable: false, configurable: true };
                return Reflect.getOwnPropertyDescriptor(t, key);
            },
        });
        elements.set(m, el);
        maps.set(el, m);
        return m;
    }

    // The Attr of an attribute one of these takes away is without an owner
    // and keeps its last value.
    for (const name of ['removeAttribute', 'removeAttributeNS', 'toggleAttribute']) {
        const native = ElementProto[name];
        Object.defineProperty(ElementProto, name, {
            value: function () {
                const m = nodes.get(this);
                if (m === undefined || m.size === 0) return native.apply(this, arguments);
                const held = [...m.values()];
                for (const a of held) a._value = a.value;
                const answer = native.apply(this, arguments);
                for (const a of held) ownerOf(a);
                return answer;
            },
            writable: true, configurable: true, enumerable: true,
        });
        Object.defineProperty(ElementProto[name], 'name', { value: name, configurable: true });
        Object.defineProperty(ElementProto[name], 'length', { value: name === 'removeAttributeNS' ? 2 : 1, configurable: true });
    }

    function def(proto, name, fn) {
        Object.defineProperty(proto, name, { value: fn, writable: true, configurable: true, enumerable: true });
    }
    Object.defineProperty(ElementProto, 'attributes', { get() { return mapFor(this); }, configurable: true, enumerable: true });
    def(ElementProto, 'getAttributeNode', function (name) { return getNode(this, name); });
    def(ElementProto, 'getAttributeNodeNS', function (ns, local) { return getNodeNS(this, ns, local); });
    def(ElementProto, 'setAttributeNode', function (attr) { return setNode(this, attr); });
    def(ElementProto, 'setAttributeNodeNS', function (attr) { return setNode(this, attr); });
    def(ElementProto, 'removeAttributeNode', function (attr) { return removeNode(this, attr); });

    const docProto = g.Document && g.Document.prototype;
    const docs = [docProto, g.document].filter((d) => d);
    for (const d of docs) {
        def(d, 'createAttribute', function (name) {
            name = String(name);
            checkName(name);
            // (An HTML document's are lower case.)
            if (this.contentType === 'text/html') name = name.replace(/[A-Z]+/g, (s) => s.toLowerCase());
            return makeAttr(null, null, name, '', this);
        });
        def(d, 'createAttributeNS', function (ns, qname) {
            ns = nsArg(ns);
            qname = String(qname);
            checkName(qname, ns);
            return makeAttr(null, ns, qname, '', this);
        });
    }

    g.Attr = Attr;
    g.NamedNodeMap = NamedNodeMap;
})();
