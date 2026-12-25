// NodeFilter, TreeWalker and NodeIterator, and document.createTreeWalker and
// createNodeIterator (DOM §6), over `__bro_dom_extras` (host_traversal.cpp).
// The host skips what whatToShow leaves out, so a filter is called for the
// other nodes alone. An iterator's place is the host's: it follows the nodes
// that are removed.
(function () {
    'use strict';

    const g = globalThis;
    const host = __bro_dom_extras;
    const construction = {};

    const ACCEPT = 1, REJECT = 2, SKIP = 3;

    function domException(message, name) {
        return typeof g.DOMException === 'function' ? new g.DOMException(message, name) : new Error(message);
    }

    // The filter's answer for `node`. `state` is the walker's: its filter is
    // not called within itself.
    function ask(state, node) {
        if (state.active)
            throw domException("Failed to execute 'acceptNode' on 'NodeFilter': The filter is running already.", 'InvalidStateError');
        const filter = state.filter;
        if (filter === null) return ACCEPT;
        state.active = true;
        try {
            if (typeof filter === 'function') return Number(filter(node)) & 0xFFFF;
            const accept = filter.acceptNode;
            if (typeof accept !== 'function')
                throw new TypeError("Failed to execute 'acceptNode' on 'NodeFilter': The provided callback is not callable.");
            return Number(accept.call(filter, node)) & 0xFFFF;
        } finally {
            state.active = false;
        }
    }

    function shown(state, node) { return (state.show >>> (node.nodeType - 1)) & 1; }
    function verdict(state, node) { return shown(state, node) ? ask(state, node) : SKIP; }

    // The arguments both factories take.
    function stateOf(method, args) {
        const what = "Failed to execute '" + method + "' on 'Document': ";
        if (args.length === 0) throw new TypeError(what + '1 argument required, but only 0 present.');
        const root = args[0], filter = args[2];
        if (!host.isNode(root) && !(g.Attr && root instanceof g.Attr))
            throw new TypeError(what + "parameter 1 is not of type 'Node'.");
        const show = args[1] === undefined ? 0xFFFFFFFF : Number(args[1]) >>> 0;
        if (filter !== null && filter !== undefined && typeof filter !== 'object' && typeof filter !== 'function')
            throw new TypeError(what + "parameter 3 is not of type 'NodeFilter'.");
        return { root, show, filter: filter === undefined ? null : filter, active: false };
    }

    class TreeWalker {
        #s;
        #current;
        constructor(key, state) {
            if (key !== construction) throw new TypeError('Illegal constructor');
            this.#s = state;
            this.#current = state.root;
        }
        get root() { return this.#s.root; }
        get whatToShow() { return this.#s.show; }
        get filter() { return this.#s.filter; }
        get currentNode() { return this.#current; }
        set currentNode(node) {
            if (!host.isNode(node) && !(g.Attr && node instanceof g.Attr))
                throw new TypeError("Failed to set the 'currentNode' property on 'TreeWalker': The provided value is not of type 'Node'.");
            this.#current = node;
        }

        parentNode() {
            const s = this.#s;
            let node = this.#current;
            while (node !== null && node !== s.root) {
                node = node.parentNode;
                if (node !== null && verdict(s, node) === ACCEPT) return this.#current = node;
            }
            return null;
        }

        #child(first) {
            const s = this.#s;
            const start = this.#current;
            let node = first ? start.firstChild : start.lastChild;
            while (node !== null) {
                const answer = verdict(s, node);
                if (answer === ACCEPT) return this.#current = node;
                if (answer === SKIP) {
                    const child = first ? node.firstChild : node.lastChild;
                    if (child !== null) { node = child; continue; }
                }
                while (node !== null) {
                    const sibling = first ? node.nextSibling : node.previousSibling;
                    if (sibling !== null) { node = sibling; break; }
                    const parent = node.parentNode;
                    if (parent === null || parent === s.root || parent === start) return null;
                    node = parent;
                }
            }
            return null;
        }
        firstChild() { return this.#child(true); }
        lastChild() { return this.#child(false); }

        #sibling(next) {
            const s = this.#s;
            let node = this.#current;
            if (node === s.root) return null;
            for (;;) {
                let sibling = next ? node.nextSibling : node.previousSibling;
                while (sibling !== null) {
                    node = sibling;
                    const answer = verdict(s, node);
                    if (answer === ACCEPT) return this.#current = node;
                    sibling = next ? node.firstChild : node.lastChild;
                    if (answer === REJECT || sibling === null) sibling = next ? node.nextSibling : node.previousSibling;
                }
                node = node.parentNode;
                if (node === null || node === s.root) return null;
                if (verdict(s, node) === ACCEPT) return null;
            }
        }
        nextSibling() { return this.#sibling(true); }
        previousSibling() { return this.#sibling(false); }

        previousNode() {
            const s = this.#s;
            let node = this.#current;
            while (node !== s.root) {
                let sibling = node.previousSibling;
                while (sibling !== null) {
                    node = sibling;
                    let answer = verdict(s, node);
                    while (answer !== REJECT) {
                        const last = node.lastChild;
                        if (last === null) break;
                        node = last;
                        answer = verdict(s, node);
                    }
                    if (answer === ACCEPT) return this.#current = node;
                    sibling = node.previousSibling;
                }
                if (node === s.root) return null;
                const parent = node.parentNode;
                if (parent === null) return null;
                node = parent;
                if (verdict(s, node) === ACCEPT) return this.#current = node;
            }
            return null;
        }

        nextNode() {
            const s = this.#s;
            let node = this.#current;
            let skip = false;
            for (;;) {
                node = host.following(node, s.root, s.show, skip);
                if (node === null) return null;
                const answer = ask(s, node);
                if (answer === ACCEPT) return this.#current = node;
                skip = answer === REJECT;
            }
        }
        get [Symbol.toStringTag]() { return 'TreeWalker'; }
    }

    class NodeIterator {
        #s;
        #place;    // the reference
        #moving;   // where a traversal under way has got to
        constructor(key, state) {
            if (key !== construction) throw new TypeError('Illegal constructor');
            this.#s = state;
            this.#place = host.position(state.root);
            this.#moving = host.position(state.root);
        }
        get root() { return this.#s.root; }
        get referenceNode() { return this.#place === null ? this.#s.root : host.positionNode(this.#place); }
        get pointerBeforeReferenceNode() { return this.#place === null || host.positionBefore(this.#place); }
        get whatToShow() { return this.#s.show; }
        get filter() { return this.#s.filter; }

        #step(forward) {
            const s = this.#s;
            if (s.active)
                throw domException("Failed to execute '" + (forward ? 'nextNode' : 'previousNode') +
                    "' on 'NodeIterator': The filter is running already.", 'InvalidStateError');
            if (this.#place === null) return null;
            host.positionMove(this.#moving, this.#place);
            for (;;) {
                const node = host.positionStep(this.#moving, forward, s.show);
                if (node === null) return null;
                if (ask(s, node) !== ACCEPT) continue;
                host.positionMove(this.#place, this.#moving);
                return node;
            }
        }
        nextNode() { return this.#step(true); }
        previousNode() { return this.#step(false); }
        detach() {}
        get [Symbol.toStringTag]() { return 'NodeIterator'; }
    }

    // A callback interface with constants: an object of its own that neither
    // `new` nor a call takes.
    const NodeFilter = function NodeFilter() { throw new TypeError('Illegal constructor'); };
    const constants = {
        FILTER_ACCEPT: ACCEPT, FILTER_REJECT: REJECT, FILTER_SKIP: SKIP,
        SHOW_ALL: 0xFFFFFFFF, SHOW_ELEMENT: 0x1, SHOW_ATTRIBUTE: 0x2, SHOW_TEXT: 0x4, SHOW_CDATA_SECTION: 0x8,
        SHOW_ENTITY_REFERENCE: 0x10, SHOW_ENTITY: 0x20, SHOW_PROCESSING_INSTRUCTION: 0x40, SHOW_COMMENT: 0x80,
        SHOW_DOCUMENT: 0x100, SHOW_DOCUMENT_TYPE: 0x200, SHOW_DOCUMENT_FRAGMENT: 0x400, SHOW_NOTATION: 0x800,
    };
    for (const name of Object.keys(constants))
        Object.defineProperty(NodeFilter, name, { value: constants[name], enumerable: true });

    for (const Interface of [TreeWalker, NodeIterator]) {
        for (const name of Object.getOwnPropertyNames(Interface.prototype)) {
            if (name !== 'constructor') Object.defineProperty(Interface.prototype, name, { enumerable: true });
        }
    }

    const documentProto = g.Document && g.Document.prototype;
    if (documentProto) {
        const factories = {
            createTreeWalker(root, whatToShow, filter) {
                return new TreeWalker(construction, stateOf('createTreeWalker', arguments));
            },
            createNodeIterator(root, whatToShow, filter) {
                return new NodeIterator(construction, stateOf('createNodeIterator', arguments));
            },
        };
        for (const name of Object.keys(factories)) {
            Object.defineProperty(factories[name], 'length', { value: 1, configurable: true });
            Object.defineProperty(documentProto, name, { value: factories[name], writable: true, enumerable: true, configurable: true });
        }
    }

    g.NodeFilter = NodeFilter;
    g.TreeWalker = TreeWalker;
    g.NodeIterator = NodeIterator;
})();
