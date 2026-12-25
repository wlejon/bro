// Candidates, certificates, and what a configuration comes to. js/rtc_connection.js has
// them from `__bro_rtc.objects`, to which js/rtc_objects.js gave the rest.
(function () {
    'use strict';

    const g = globalThis;
    const N = g.__bro_rtc;
    const { state, own, guard, inside, define } = N.objects;
    const { domError, missing, tag } = g.__bro_media.shared;

    // A number as WebIDL's [EnforceRange] has it.
    function whole(v, most, what) {
        const n = Number(v);
        if (!Number.isFinite(n) || Math.trunc(n) < 0 || Math.trunc(n) > most) {
            throw new TypeError(what + ' has to be from 0 to ' + most);
        }
        return Math.trunc(n);
    }

    // ---- candidates --------------------------------------------------------

    const PARTS = ['foundation', 'component', 'priority', 'address', 'protocol', 'port', 'type', 'tcpType', 'relatedAddress',
        'relatedPort'];
    const KINDS = ['host', 'srflx', 'prflx', 'relay'];

    // All of them null for a text that is no candidate.
    function partsOf(text) {
        const parts = {};
        for (const key of PARTS) parts[key] = null;
        const words = text.replace(/^(a=)?candidate:/i, '').trim().split(/\s+/);
        if (words.length < 8 || words[6].toLowerCase() !== 'typ') return parts;
        const kind = words[7].toLowerCase(), port = Number(words[5]), priority = Number(words[3]);
        if (!KINDS.includes(kind) || !Number.isInteger(port) || !Number.isInteger(priority)) return parts;
        parts.foundation = words[0];
        parts.component = words[1] === '2' ? 'rtcp' : 'rtp';
        parts.protocol = words[2].toLowerCase();
        parts.priority = priority;
        parts.address = words[4];
        parts.port = port;
        parts.type = kind;
        for (let i = 8; i + 1 < words.length; i += 2) {
            const key = words[i].toLowerCase(), value = words[i + 1];
            if (key === 'raddr') parts.relatedAddress = value;
            else if (key === 'rport') parts.relatedPort = Number(value);
            else if (key === 'tcptype') parts.tcpType = value.toLowerCase();
            else if (key === 'ufrag') parts.ufrag = value;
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
            const text = (v) => (missing(v) ? null : String(v));
            state.set(this, {
                candidate, sdpMid: text(from.sdpMid),
                sdpMLineIndex: missing(from.sdpMLineIndex) ? null : Number(from.sdpMLineIndex) & 0xffff,
                usernameFragment: missing(from.usernameFragment) ? ufrag || null : String(from.usernameFragment),
                relayProtocol: text(from.relayProtocol), url: text(from.url), ...parts,
            });
        }
        toJSON() {
            const { candidate, sdpMid, sdpMLineIndex, usernameFragment } = own(this, RTCIceCandidate);
            return { candidate, sdpMid, sdpMLineIndex, usernameFragment };
        }
    }
    tag(RTCIceCandidate, 'RTCIceCandidate');
    for (const key of ['candidate', 'sdpMid', 'sdpMLineIndex', 'usernameFragment', 'relayProtocol', 'url', ...PARTS]) {
        Object.defineProperty(RTCIceCandidate.prototype, key, {
            get() { return own(this, RTCIceCandidate)[key]; }, enumerable: true, configurable: true,
        });
    }

    // ---- certificates ------------------------------------------------------

    const MONTH = 30 * 24 * 3600 * 1000;   // as long as one is good

    class RTCCertificate {
        constructor(key, lasts, bits) {
            guard(key);
            state.set(this, { native: N.certificate(bits || 0) });
            define(this, { expires: Date.now() + Math.min(lasts, MONTH) });
        }
        getFingerprints() {
            const [algorithm, value] = own(this, RTCCertificate).native.print().split(' ');
            return [{ algorithm, value: value.toLowerCase() }];
        }
    }
    tag(RTCCertificate, 'RTCCertificate');

    // generateCertificate's: ECDSA with P-256, or RSA of 2048 bits and more.
    function makeCertificate(algorithm) {
        const a = typeof algorithm === 'string' ? { name: algorithm } : algorithm || {};
        const lasts = missing(a.expires) ? MONTH : whole(a.expires, Number.MAX_SAFE_INTEGER, 'expires');
        const name = String(a.name).toUpperCase();
        if (name === 'ECDSA') {
            if (a.namedCurve === 'P-256') return new RTCCertificate(inside, lasts, 0);
        } else if (name === 'RSASSA-PKCS1-V1_5') {
            const hash = a.hash && typeof a.hash === 'object' ? a.hash.name : a.hash;
            const e = a.publicExponent ? Array.from(a.publicExponent) : [];
            const bits = Number(a.modulusLength);
            if (String(hash).toUpperCase() === 'SHA-256' && e.join() === '1,0,1' && bits >= 2048 && bits <= 8192 && bits % 8 === 0) {
                return new RTCCertificate(inside, lasts, bits);
            }
        }
        throw domError('NotSupportedError', 'generateCertificate: ECDSA with P-256, or RSASSA-PKCS1-v1_5 with SHA-256 and 65537');
    }

    // ---- the configuration -------------------------------------------------

    const MOST_USER = 509;   // bytes of a TURN username (RFC 8489)

    // A sequence<> of a dictionary: null is none.
    function listOf(v, what) {
        if (v === undefined) return [];
        if (v === null || typeof v !== 'object' || typeof v[Symbol.iterator] !== 'function') {
            throw new TypeError(what + ' is not a list');
        }
        return Array.from(v);
    }

    function configured(config) {
        if (!missing(config) && typeof config !== 'object' && typeof config !== 'function') {
            throw new TypeError('the configuration is not an object');
        }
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
        if (c.iceCandidatePoolSize !== undefined) shown.iceCandidatePoolSize = whole(c.iceCandidatePoolSize, 255, 'iceCandidatePoolSize');
        for (const cert of listOf(c.certificates, 'certificates')) {
            if (!(cert instanceof RTCCertificate)) throw new TypeError('certificates: one of them is no RTCCertificate');
            if (cert.expires <= Date.now()) throw domError('InvalidAccessError', 'a certificate has expired');
            shown.certificates.push(cert);
        }
        const servers = [];
        for (const server of listOf(c.iceServers, 'iceServers')) {
            if (missing(server) || typeof server !== 'object' || server.urls === undefined) {
                throw new TypeError('iceServers: a server needs its urls');
            }
            const several = server.urls !== null && typeof server.urls === 'object' && typeof server.urls[Symbol.iterator] === 'function';
            const urls = several ? Array.from(server.urls, String) : [String(server.urls)];
            if (!urls.length) throw domError('SyntaxError', 'iceServers: a server needs its urls');
            const s = { urls };
            for (const key of ['username', 'credential']) if (server[key] !== undefined) s[key] = String(server[key]);
            for (const url of urls) {
                const kind = N.server(url);
                if (kind === 0) throw domError('SyntaxError', "iceServers: '" + url + "' is no STUN or TURN URL");
                if (kind === 2 && (s.username === undefined || s.credential === undefined)) {
                    throw domError('InvalidAccessError', 'iceServers: a TURN server needs a username and a credential');
                }
                if (kind === 2 && new g.TextEncoder().encode(s.username).length > MOST_USER) {
                    throw domError('InvalidAccessError', 'iceServers: the username is too long');
                }
                servers.push({ url, user: s.username, password: s.credential });
            }
            shown.iceServers.push(s);
        }
        return { shown, servers, relayOnly: shown.iceTransportPolicy === 'relay' };
    }

    Object.assign(N.objects, { whole, MONTH, configured, makeCertificate, RTCIceCandidate, RTCCertificate });
    Object.assign(g, { RTCIceCandidate, RTCCertificate });
})();
