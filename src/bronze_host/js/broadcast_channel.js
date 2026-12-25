// BroadcastChannel over the table in host_broadcast_channel.cpp.
(function () {
    'use strict';

    const g = globalThis;
    const native = g.__bro_broadcast;
    if (!native) return;

    const open = new Map();  // number -> BroadcastChannel

    class BroadcastChannel extends g.EventTarget {
        #id;
        #name;
        #handlers = { message: null, messageerror: null };
        constructor(name) {
            if (arguments.length < 1) throw new TypeError('BroadcastChannel: a name is needed');
            super();
            this.#name = String(name);
            this.#id = native.open(this.#name);
            open.set(this.#id, this);
        }
        #handle(type, fn) {
            const was = this.#handlers[type];
            if (was) this.removeEventListener(type, was);
            const now = typeof fn === 'function' ? fn : null;
            this.#handlers[type] = now;
            if (now) this.addEventListener(type, now);
        }
        get name() { return this.#name; }
        get onmessage() { return this.#handlers.message; }
        set onmessage(fn) { this.#handle('message', fn); }
        get onmessageerror() { return this.#handlers.messageerror; }
        set onmessageerror(fn) { this.#handle('messageerror', fn); }
        postMessage(message) {
            if (arguments.length < 1) throw new TypeError('postMessage: a message is needed');
            if (!open.has(this.#id)) throw new g.DOMException('the BroadcastChannel is closed', 'InvalidStateError');
            const at = g.location;
            native.post(this.#id, message, (at && at.origin) || 'bro://app');
        }
        close() {
            if (open.delete(this.#id)) native.close(this.#id);
        }
        get [Symbol.toStringTag]() { return 'BroadcastChannel'; }
    }

    native.on((id, data, origin, read) => {
        if (id === 'reset') {
            open.clear();
            return;
        }
        const channel = open.get(id);  // none: closed meanwhile
        if (channel) channel.dispatchEvent(new g.MessageEvent(read ? 'message' : 'messageerror', { data, origin }));
    });

    g.BroadcastChannel = BroadcastChannel;
})();
