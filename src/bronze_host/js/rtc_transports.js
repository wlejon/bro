// What a connection runs over: RTCIceTransport, RTCDtlsTransport and
// RTCSctpTransport. js/rtc_connection.js has them from `__bro_rtc.objects`.
//
// They are looked at, not told: `lookAtTransports` asks the connection how they
// are, and fires for what has changed since.
(function () {
    'use strict';

    const g = globalThis;
    const N = g.__bro_rtc;
    const { state, own, guard, inside, fire, RTCIceCandidate } = N.objects;
    const { tag, handler } = g.__bro_media.shared;

    // ---- ICE ---------------------------------------------------------------

    // `now`: {role, state, gathering, local, remote: {usernameFragment, password} or null,
    // localCandidates, remoteCandidates: [{candidate, sdpMid, sdpMLineIndex, usernameFragment}],
    // selected: {local, remote}, two of the same, or null}
    const NOTHING = {
        role: 'unknown', state: 'new', gathering: 'new', local: null, remote: null, localCandidates: [], remoteCandidates: [],
        selected: null,
    };

    class RTCIceTransport extends EventTarget {
        constructor(key) {
            guard(key);
            super();
            state.set(this, { now: NOTHING, pair: null, pairKey: '', candidates: new Map() });
        }
        get role() { return own(this, RTCIceTransport).now.role; }
        get component() { own(this, RTCIceTransport); return 'rtp'; }
        get state() { return own(this, RTCIceTransport).now.state; }
        get gatheringState() { return own(this, RTCIceTransport).now.gathering; }
        getLocalCandidates() { return shown(own(this, RTCIceTransport), 'localCandidates'); }
        getRemoteCandidates() { return shown(own(this, RTCIceTransport), 'remoteCandidates'); }
        getSelectedCandidatePair() { return own(this, RTCIceTransport).pair; }
        getLocalParameters() { return parameters(own(this, RTCIceTransport).now.local); }
        getRemoteParameters() { return parameters(own(this, RTCIceTransport).now.remote); }
    }
    tag(RTCIceTransport, 'RTCIceTransport');
    for (const type of ['statechange', 'gatheringstatechange', 'selectedcandidatepairchange']) handler(RTCIceTransport, type);

    const parameters = (p) => (p ? { usernameFragment: p.usernameFragment, password: p.password } : null);

    // The same object for the same candidate.
    function candidateOf(s, side, init) {
        const key = [side, init.sdpMid, init.usernameFragment, init.candidate].join('\n');
        let c = s.candidates.get(key);
        if (!c) s.candidates.set(key, c = new RTCIceCandidate(init));
        return c;
    }
    const shown = (s, side) => s.now[side].map((init) => candidateOf(s, side, init));

    function lookAtIce(object, now, tell) {
        const s = state.get(object);
        const was = s.now;
        if (was.state === 'closed') return;
        s.now = now;
        const { selected } = now;
        const pairKey = selected ? selected.local.candidate + '\n' + selected.remote.candidate : '';
        const other = pairKey !== s.pairKey;
        s.pairKey = pairKey;
        if (other) {
            s.pair = selected ? Object.freeze({
                local: candidateOf(s, 'localCandidates', selected.local),
                remote: candidateOf(s, 'remoteCandidates', selected.remote),
            }) : null;
        }
        if (!tell) return;
        if (now.gathering !== was.gathering) fire(object, 'gatheringstatechange');
        if (other) fire(object, 'selectedcandidatepairchange');
        if (now.state !== was.state) fire(object, 'statechange');
    }

    // ---- DTLS and SCTP -----------------------------------------------------

    class RTCDtlsTransport extends EventTarget {
        constructor(key, id) {
            guard(key);
            super();
            state.set(this, { id, seen: false, state: 'new', ice: new RTCIceTransport(inside), remote: [] });
        }
        get iceTransport() { return own(this, RTCDtlsTransport).ice; }
        get state() { return own(this, RTCDtlsTransport).state; }
        // DER, once it is connected.
        getRemoteCertificates() { return own(this, RTCDtlsTransport).remote.map((bytes) => bytes.slice().buffer); }
    }
    tag(RTCDtlsTransport, 'RTCDtlsTransport');
    for (const type of ['statechange', 'error']) handler(RTCDtlsTransport, type);

    class RTCSctpTransport extends EventTarget {
        constructor(key, transport) {
            guard(key);
            super();
            state.set(this, { transport, state: 'connecting', most: 65536, channels: null });
        }
        get transport() { return own(this, RTCSctpTransport).transport; }
        get state() { return own(this, RTCSctpTransport).state; }
        get maxMessageSize() { return own(this, RTCSctpTransport).most || Infinity; }
        get maxChannels() { return own(this, RTCSctpTransport).channels; }
    }
    tag(RTCSctpTransport, 'RTCSctpTransport');
    handler(RTCSctpTransport, 'statechange');

    // Those that share a transport share the object.
    function transportOf(p, id) {
        let t = p.transports.get(id);
        if (!t) {
            t = new RTCDtlsTransport(inside, id);
            p.transports.set(id, t);
            lookAt(p, t, false);
        }
        return t;
    }

    function set(object, value, tell) {
        const s = state.get(object);
        if (s.state === value || s.state === 'closed') return;
        s.state = value;
        if (tell) fire(object, 'statechange');
    }

    function lookAt(p, t, tell) {
        const s = state.get(t);
        if (p.closed) {
            closed(t);
            return;
        }
        const mid = p.native.transportMid(s.id);
        if (!mid) {
            // Not made yet, or what ran over it runs over another now, or ended.
            if (!s.seen) return;
            lookAtIce(s.ice, Object.assign({}, state.get(s.ice).now, { state: 'closed', selected: null }), tell);
            set(t, 'closed', tell);
            p.transports.delete(s.id);
            return;
        }
        s.seen = true;
        lookAtIce(s.ice, p.native.iceTransport(mid), tell);
        if (p.closed) return;   // by who was told
        const now = p.native.transportState(mid);
        if (now === 'connected') s.remote = p.native.remoteCertificates(mid);
        set(t, now, tell);
    }

    function lookAtTransports(p, tell) {
        for (const t of Array.from(p.transports.values())) {
            lookAt(p, t, tell);
            if (p.closed) return;
        }
        // {transport, mid, maxMessageSize}: from the first description of ours on that has data
        const data = p.native.dataTransport();
        if (data) {
            const transport = transportOf(p, data.transport);
            if (!p.sctp) p.sctp = new RTCSctpTransport(inside, transport);
            const s = state.get(p.sctp);
            s.transport = transport;   // a bundle may have put it on another
            s.most = data.maxMessageSize;
        }
        if (!p.sctp) return;
        const under = p.sctp.transport.state;
        if (under === 'closed' || under === 'failed') set(p.sctp, 'closed', tell);
    }

    // The association is up; of its channels, which js/rtc_channels.js has seen to.
    function sctpConnected(p, channels) {
        if (!p.sctp) return;
        state.get(p.sctp).channels = channels;
        set(p.sctp, 'connected', true);
    }

    function closed(t) {
        const s = state.get(t);
        const { ice } = s;
        const i = state.get(ice);
        i.now = Object.assign({}, i.now, { state: 'closed', selected: null });
        i.pair = null;
        s.state = 'closed';
    }

    // The page closed the connection, and is not told of it.
    function closeTransports(p) {
        for (const t of p.transports.values()) closed(t);
        if (p.sctp) state.get(p.sctp).state = 'closed';
    }

    Object.assign(N.objects, { transportOf, lookAtTransports, sctpConnected, closeTransports });
    Object.assign(g, { RTCIceTransport, RTCDtlsTransport, RTCSctpTransport });
})();
