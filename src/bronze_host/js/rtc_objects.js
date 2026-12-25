// What the rest of WebRTC's JavaScript is written with: the state behind the
// objects a page holds, how they are told of things, errors, events, and
// descriptions. The other js/rtc_*.js have them from `__bro_rtc.objects`,
// to which each adds its own.
(function () {
    'use strict';

    const g = globalThis;
    const N = g.__bro_rtc;
    const { domError, missing, tag } = g.__bro_media.shared;

    const state = new WeakMap();   // of each object given to the page
    function own(object, C) {
        const s = state.get(object);
        if (!s || !(object instanceof C)) throw new TypeError('Illegal invocation');
        return s;
    }
    const inside = Symbol('inside');   // who may construct what the page may not
    function guard(key) {
        if (key !== inside) throw new TypeError('Illegal constructor');
    }
    const define = (object, values) => {
        for (const key of Object.keys(values)) Object.defineProperty(object, key, { value: values[key], enumerable: true });
    };

    // An event of ours, never sent from within a call of the page's. What
    // it leads to, promises too, is done before the next one: a page may
    // wait for one after the other.
    function tell(target, event) {
        target.dispatchEvent(event);
        N.checkpoint();
    }
    const fire = (target, type) => tell(target, new Event(type));

    // What a promise of ours comes to, in a task of its own: never before the
    // call that gave the promise is long over.
    const inTask = (fn) => new Promise((resolve, reject) => {
        g.setTimeout(() => {
            try { resolve(fn()); } catch (e) { reject(e); }
        }, 0);
    });

    // ---- errors and events -------------------------------------------------

    function RTCError(init, message) {
        if (!new.target) throw new TypeError("RTCError: use the 'new' operator");
        if (!init || missing(init.errorDetail)) throw new TypeError('RTCError: needs an errorDetail');
        const e = new g.DOMException(missing(message) ? '' : String(message), 'OperationError');
        Object.setPrototypeOf(e, new.target.prototype);
        const or = (v) => (missing(v) ? null : v);
        define(e, {
            errorDetail: String(init.errorDetail), sdpLineNumber: or(init.sdpLineNumber), sctpCauseCode: or(init.sctpCauseCode),
            receivedAlert: or(init.receivedAlert), sentAlert: or(init.sentAlert),
        });
        return e;
    }
    RTCError.prototype = Object.create(g.DOMException.prototype, {
        constructor: { value: RTCError, writable: true, configurable: true },
    });
    tag(RTCError, 'RTCError');

    // The error of a native call, thrown; else what it returned.
    function checked(r) {
        if (!r || typeof r !== 'object' || !r.error) return r;
        if (r.error === 'sdp-syntax-error') throw new RTCError({ errorDetail: r.error, sdpLineNumber: r.line }, r.message);
        throw domError(r.error, r.message);
    }

    // What an event cannot be without.
    function needed(init, name, key) {
        if (!init || missing(init[key])) throw new TypeError(name + ': the `' + key + '` member is required');
        return init[key];
    }

    class RTCErrorEvent extends Event {
        constructor(type, init) {
            super(type, init);
            define(this, { error: needed(init, 'RTCErrorEvent', 'error') });
        }
    }
    class RTCPeerConnectionIceEvent extends Event {
        constructor(type, init) {
            super(type, init);
            define(this, { candidate: (init && init.candidate) || null, url: (init && init.url) || null });
        }
    }
    class RTCDataChannelEvent extends Event {
        constructor(type, init) {
            super(type, init);
            define(this, { channel: needed(init, 'RTCDataChannelEvent', 'channel') });
        }
    }
    class RTCTrackEvent extends Event {
        constructor(type, init) {
            super(type, init);
            const of = (key) => needed(init, 'RTCTrackEvent', key);
            define(this, {
                receiver: of('receiver'), track: of('track'), transceiver: of('transceiver'),
                streams: Object.freeze(Array.from(init.streams || [])),
            });
        }
    }
    tag(RTCErrorEvent, 'RTCErrorEvent');
    tag(RTCPeerConnectionIceEvent, 'RTCPeerConnectionIceEvent');
    tag(RTCDataChannelEvent, 'RTCDataChannelEvent');
    tag(RTCTrackEvent, 'RTCTrackEvent');

    // ---- descriptions ------------------------------------------------------

    const TYPES = ['offer', 'pranswer', 'answer', 'rollback'];

    class RTCSessionDescription {
        constructor(init) {
            const type = init && init.type;
            if (!TYPES.includes(type)) throw new TypeError("RTCSessionDescription: '" + type + "' is not a type of description");
            define(this, { type, sdp: missing(init.sdp) ? '' : String(init.sdp) });
        }
        toJSON() { return { type: this.type, sdp: this.sdp }; }
    }
    tag(RTCSessionDescription, 'RTCSessionDescription');

    N.objects = {
        state, own, inside, guard, define, tell, fire, inTask, checked, TYPES, RTCError, RTCErrorEvent, RTCPeerConnectionIceEvent,
        RTCDataChannelEvent, RTCTrackEvent, RTCSessionDescription,
    };
    Object.assign(g, {
        RTCError, RTCErrorEvent, RTCPeerConnectionIceEvent, RTCDataChannelEvent, RTCTrackEvent, RTCSessionDescription,
    });
})();
