// The part of WebRTC that is no connection yet: its errors and events,
// descriptions, candidates, certificates, and what a configuration comes to.
// js/rtc.js has them from `__bro_rtc.objects`.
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

    // ---- descriptions and candidates ---------------------------------------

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

    function partsOf(text) {
        const parts = {
            foundation: null, component: null, priority: null, address: null, protocol: null, port: null, type: null,
            tcpType: null, relatedAddress: null, relatedPort: null,
        };
        const words = text.replace(/^(a=)?candidate:/, '').trim().split(/\s+/);
        if (words.length < 8 || words[6] !== 'typ') return parts;
        parts.foundation = words[0];
        parts.component = words[1] === '2' ? 'rtcp' : 'rtp';
        parts.protocol = words[2].toLowerCase();
        parts.priority = Number(words[3]);
        parts.address = words[4];
        parts.port = Number(words[5]);
        parts.type = words[7];
        for (let i = 8; i + 1 < words.length; i += 2) {
            if (words[i] === 'raddr') parts.relatedAddress = words[i + 1];
            else if (words[i] === 'rport') parts.relatedPort = Number(words[i + 1]);
            else if (words[i] === 'tcptype') parts.tcpType = words[i + 1];
            else if (words[i] === 'ufrag') parts.ufrag = words[i + 1];
        }
        return parts;
    }

    class RTCIceCandidate {
        constructor(init) {
            const from = init || {};
            if (missing(from.sdpMid) && missing(from.sdpMLineIndex)) {
                throw new TypeError('RTCIceCandidate: needs an sdpMid or an sdpMLineIndex');
            }
            const candidate = missing(from.candidate) ? '' : String(from.candidate);
            const { ufrag, ...parts } = partsOf(candidate);
            define(this, {
                candidate,
                sdpMid: missing(from.sdpMid) ? null : String(from.sdpMid),
                sdpMLineIndex: missing(from.sdpMLineIndex) ? null : Number(from.sdpMLineIndex),
                usernameFragment: missing(from.usernameFragment) ? ufrag || null : String(from.usernameFragment),
                ...parts,
            });
        }
        toJSON() {
            const { candidate, sdpMid, sdpMLineIndex, usernameFragment } = this;
            return { candidate, sdpMid, sdpMLineIndex, usernameFragment };
        }
    }
    tag(RTCIceCandidate, 'RTCIceCandidate');

    // ---- certificates and configuration ------------------------------------

    const MONTH = 30 * 24 * 3600 * 1000;   // as long as one is good

    class RTCCertificate {
        constructor(key, lasts) {
            guard(key);
            state.set(this, { native: N.certificate() });
            define(this, { expires: Date.now() + Math.min(lasts, MONTH) });
        }
        getFingerprints() {
            const [algorithm, value] = own(this, RTCCertificate).native.print().split(' ');
            return [{ algorithm, value: value.toLowerCase() }];
        }
    }
    tag(RTCCertificate, 'RTCCertificate');

    function configured(config) {
        const c = config || {};
        const shown = {
            iceServers: [], iceTransportPolicy: 'all', bundlePolicy: 'balanced', rtcpMuxPolicy: 'require',
            certificates: [], iceCandidatePoolSize: 0,
        };
        const among = (key, values) => {
            if (c[key] === undefined) return;
            if (!values.includes(c[key])) throw new TypeError(key + ": '" + c[key] + "' is none of " + values.join(', '));
            shown[key] = c[key];
        };
        among('iceTransportPolicy', ['all', 'relay']);
        among('bundlePolicy', ['balanced', 'max-compat', 'max-bundle']);
        among('rtcpMuxPolicy', ['require', 'negotiate']);
        if (shown.rtcpMuxPolicy === 'negotiate') throw domError('NotSupportedError', 'rtcpMuxPolicy: only "require"');
        if (c.iceCandidatePoolSize !== undefined) shown.iceCandidatePoolSize = Number(c.iceCandidatePoolSize) & 255;
        for (const cert of c.certificates || []) {
            own(cert, RTCCertificate);
            if (cert.expires <= Date.now()) throw domError('InvalidAccessError', 'a certificate has expired');
            shown.certificates.push(cert);
        }
        const servers = [];
        for (const server of c.iceServers || []) {
            if (missing(server.urls)) throw new TypeError('iceServers: a server needs its urls');
            const urls = Array.isArray(server.urls) ? server.urls.map(String) : [String(server.urls)];
            if (!urls.length) throw domError('SyntaxError', 'iceServers: a server needs its urls');
            for (const url of urls) {
                const kind = N.server(url);
                if (kind === 0) throw domError('SyntaxError', "iceServers: '" + url + "' is no STUN or TURN URL");
                if (kind === 2 && (missing(server.username) || missing(server.credential))) {
                    throw domError('InvalidAccessError', 'iceServers: a TURN server needs a username and a credential');
                }
                servers.push({ url, user: server.username, password: server.credential });
            }
            shown.iceServers.push(Object.assign({}, server, { urls: Array.isArray(server.urls) ? urls : urls[0] }));
        }
        return { shown, servers, relayOnly: shown.iceTransportPolicy === 'relay' };
    }

    N.objects = {
        state, own, inside, guard, define, checked, TYPES, MONTH, configured, RTCError, RTCErrorEvent, RTCPeerConnectionIceEvent,
        RTCDataChannelEvent, RTCTrackEvent, RTCSessionDescription, RTCIceCandidate, RTCCertificate,
    };
    Object.assign(g, {
        RTCError, RTCErrorEvent, RTCPeerConnectionIceEvent, RTCDataChannelEvent, RTCTrackEvent, RTCSessionDescription,
        RTCIceCandidate, RTCCertificate,
    });
})();
