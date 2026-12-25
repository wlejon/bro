// RTCPeerConnection (docs/webrtc-api.js) over `__bro_rtc` (host_rtc.cpp),
// which decides and does everything between two calls of ours. The objects it
// gives out are js/rtc_media.js', js/rtc_channels.js' and js/rtc_transports.js';
// here are the order of its operations, and the events.
//
// What changes a description is done one after another (`chain`), and its
// promise settles in a task of its own, after the events that come of it. What
// the network does is asked for once a frame (`next`), and the network wakes
// the page for it.
(function () {
    'use strict';

    const g = globalThis;
    const M = g.__bro_media;
    const N = g.__bro_rtc;
    const { domError, report, missing, tag, handler } = M.shared;
    const { ownTrack, ownStream, streamClass, mute, change, eachFrame } = M.capture;
    const {
        state, own, inside, tell, fire, inTask, checked, TYPES, MONTH, configured, makeCertificate, RTCPeerConnectionIceEvent,
        RTCTrackEvent, RTCSessionDescription, RTCIceCandidate, RTCCertificate, lookAtTransports, closeTransports, createChannel,
        heardOfChannel, closeChannels, idsOf, encodingsOf, settleEncodings, entry, feed, halt, transportFor, makeTransceiver,
        lookAtTransceivers, DIRECTIONS, RTCRtpSender, askStats, heardStats, closeStats,
    } = N.objects;

    const attempt = (fn) => {
        try { return Promise.resolve(fn()); } catch (e) { return Promise.reject(e); }
    };

    const open = new Set();

    function usable(object) {
        const p = own(object, RTCPeerConnection);
        if (p.closed) throw domError('InvalidStateError', 'the connection is closed');
        return p;
    }

    // ---- one thing after another -------------------------------------------

    // `run` when what came before it is done: at once if there is nothing, and
    // then an error is known at once too. Its promise never settles when the
    // connection is closed meanwhile.
    function chain(p, run) {
        return new Promise((resolve, reject) => {
            const done = (settle, value) => {
                if (p.closed) return;
                settle(value);
                p.operations.shift();
                if (p.operations.length) {
                    p.operations[0]();
                } else if (p.lookAgain) {
                    p.lookAgain = false;
                    updateNeeded(p);
                }
            };
            p.operations.push(() => {
                let result;
                try {
                    result = run();
                } catch (e) {
                    done(reject, e);
                    return;
                }
                Promise.resolve(result).then((value) => done(resolve, value), (e) => done(reject, e));
            });
            if (p.operations.length === 1) p.operations[0]();
        });
    }

    // `negotiationneeded` is told once, while nothing is being negotiated.
    function updateNeeded(p) {
        if (p.operations.length) {
            p.lookAgain = true;
            return;
        }
        g.setTimeout(() => {
            if (p.closed) return;
            if (p.operations.length) {
                p.lookAgain = true;
                return;
            }
            // If it is not stable, it is looked at again when all is settled.
            if (p.signaling !== 'stable') return;
            if (!p.native.negotiationNeeded()) {
                p.needed = false;
                return;
            }
            if (p.needed) return;
            p.needed = true;
            fire(p.pc, 'negotiationneeded');
        }, 0);
    }

    // ---- descriptions ------------------------------------------------------

    function streamNamed(p, id) {
        let stream = p.streams.get(id);
        if (!stream) {
            stream = new (streamClass())();
            ownStream(stream).id = id;
            p.streams.set(id, stream);
        }
        return stream;
    }

    function become(p, signaling) {
        if (p.signaling === signaling) return;
        p.signaling = signaling;
        fire(p.pc, 'signalingstatechange');
    }

    // The tracks that came and went. One that goes on in other streams is told
    // of again when it came to one.
    function applyTracks(p, changes) {
        const quiet = [], left = [], joined = [], told = [];
        for (const c of changes) {
            const t = p.transceivers.get(c.transceiver);
            if (!t) continue;
            const r = state.get(t.receiver);
            const streams = c.added ? c.streams.map((id) => streamNamed(p, id)) : [];
            const fresh = streams.filter((s) => !r.streams.includes(s));
            for (const s of r.streams) if (!streams.includes(s)) left.push([s, r.track]);
            for (const s of fresh) joined.push([s, r.track]);
            if (!c.added) {
                quiet.push(t);
            } else if (!r.receiving || fresh.length) {
                if (c.track && ownTrack(r.track).muted) ownTrack(r.track).id = c.track;
                told.push({ receiver: t.receiver, track: r.track, streams, transceiver: t.object });
            }
            r.streams = streams;
            r.receiving = c.added;
        }
        for (const t of quiet) {
            t.source.known = t.source.native.heard();
            mute(t.source, true);
        }
        for (const [stream, track] of left) change(stream, track, false);
        for (const [stream, track] of joined) change(stream, track, true);
        N.checkpoint();
        for (const init of told) {
            if (p.closed) return;
            tell(p.pc, new RTCTrackEvent('track', init));
        }
    }

    // A description was applied: the page's objects follow, and it is told.
    function applied(p, changes, signaling) {
        if (p.closed) return;
        lookAtTransceivers(p);
        for (const id of changes.removed) {
            const t = p.transceivers.get(id);
            if (!t) continue;
            entry(t);
            halt(t, true);
        }
        for (const t of p.transceivers.values()) transportFor(t);
        if (changes.rolledBack) become(p, 'stable');
        if (!p.closed) become(p, signaling);
        if (!p.closed) applyTracks(p, changes.tracks);
        for (const id of changes.removed) p.transceivers.delete(id);
        if (p.closed) return;
        for (const t of p.transceivers.values()) {
            settleEncodings(t, signaling);
            // Parameters that were given out before are of another agreement.
            if (signaling !== 'have-local-offer') state.get(t.sender).transaction = '';
            feed(t);
        }
        lookAtStates(p);
        if (p.closed || signaling !== 'stable') return;
        p.needed = false;
        updateNeeded(p);
    }

    // What is heard of the network meanwhile waits until the page knows of it.
    function describe(p, set, type, sdp) {
        const changes = checked(set.call(p.native, type, sdp));
        const signaling = p.native.signaling();
        p.applying = true;
        return inTask(() => {
            p.applying = false;
            applied(p, changes, signaling);
            g.setTimeout(listen, 0, p);
        });
    }

    // The same object for as long as the description is the same.
    function description(p, which) {
        const had = p.descriptions[which] || null;
        if (p.closed || p.applying) return had;
        const d = p.native.description(which);
        if (!d) return p.descriptions[which] = null;
        if (had && had.sdp === d.sdp && had.type === d.type) return had;
        return p.descriptions[which] = new RTCSessionDescription(d);
    }
    const DESCRIPTIONS = ['currentLocal', 'currentRemote', 'pendingLocal', 'pendingRemote'];

    // ---- what the network says ---------------------------------------------

    // The states as of what was heard last; each change is told.
    function lookAtStates(p) {
        lookAtTransports(p, true);
        if (p.closed) return;
        const was = p.states;
        const s = p.states = p.native.states();
        if (s.gathering !== was.gathering) {
            fire(p.pc, 'icegatheringstatechange');
            if (s.gathering === 'complete' && !p.closed) tell(p.pc, new RTCPeerConnectionIceEvent('icecandidate', { candidate: null }));
        }
        if (s.ice !== was.ice && !p.closed) fire(p.pc, 'iceconnectionstatechange');
        if (s.connection !== was.connection && !p.closed) fire(p.pc, 'connectionstatechange');
    }

    function foundCandidate(p, text, e) {
        const candidate = new RTCIceCandidate({
            candidate: text, sdpMid: e.mid, sdpMLineIndex: e.section < 0 ? null : e.section, usernameFragment: e.ufrag,
        });
        tell(p.pc, new RTCPeerConnectionIceEvent('icecandidate', { candidate }));
    }

    function heard(p, e) {
        if (e.kind === 'candidate') {
            foundCandidate(p, e.candidate, e);
        } else if (e.kind === 'state') {
            // An empty one says that a section has no more.
            if (e.ended) foundCandidate(p, '', e);
            if (!p.closed) lookAtStates(p);
        } else if (e.kind === 'stats') {
            heardStats(p, e);
        } else {
            heardOfChannel(p, e);
        }
    }

    function listen(p) {
        let e;
        while (!p.closed && !p.applying && (e = p.native.next())) {
            try { heard(p, e); } catch (error) { report(error); }
        }
    }

    function poll(time) {
        for (const p of Array.from(open)) {
            listen(p);
            if (p.closed) continue;
            for (const t of p.transceivers.values()) {
                const { feeding } = state.get(t.sender);
                if (feeding && t.kind === 'video') feeding.native.tick(time);
                if (!ownTrack(t.receiver.track).muted) continue;
                if (t.source.native.heard() > t.source.known) mute(t.source, false);
            }
        }
    }

    // ---- the connection ----------------------------------------------------

    // offerToReceiveAudio and offerToReceiveVideo, of an older time.
    function wantToReceive(pc, p, options) {
        for (const [key, kind] of [['offerToReceiveAudio', 'audio'], ['offerToReceiveVideo', 'video']]) {
            if (options[key] === undefined) continue;
            const all = lookAtTransceivers(p).filter((t) => t.kind === kind && !t.last.stopping);
            const receiving = all.filter((t) => /recv/.test(t.last.direction));
            if (options[key]) {
                if (!receiving.length) pc.addTransceiver(kind, { direction: 'recvonly' });
                continue;
            }
            for (const t of receiving) p.native.setDirection(t.id, t.last.direction === 'sendrecv' ? 'sendonly' : 'inactive');
        }
    }

    class RTCPeerConnection extends EventTarget {
        constructor(config) {
            const c = configured(config);
            super();
            if (!c.shown.certificates.length) c.shown.certificates.push(new RTCCertificate(inside, MONTH, 0));
            const certificate = state.get(c.shown.certificates[0]).native;
            const native = N.open({
                servers: c.servers, relayOnly: c.relayOnly, bundlePolicy: c.shown.bundlePolicy, certificate,
            });
            const p = {
                pc: this, native, config: c.shown, closed: false, signaling: 'stable',
                needed: false, lookAgain: false, operations: [], applying: false,
                states: { gathering: 'new', ice: 'new', connection: 'new' }, descriptions: {},
                transceivers: new Map(), streams: new Map(), transports: new Map(),
                sctp: null, sctpClient: false, channels: new Map(), opened: 0, ended: 0,
                stats: new Map(), asked: 0,
                chain: (run) => chain(p, run), changed: () => updateNeeded(p), report: (t, type) => askStats(p, t, type),
            };
            state.set(this, p);
            open.add(p);
            eachFrame(poll, true);
        }

        static generateCertificate(algorithm) { return attempt(() => makeCertificate(algorithm)); }

        get signalingState() {
            const p = own(this, RTCPeerConnection);
            return p.closed ? 'closed' : p.signaling;
        }
        get iceGatheringState() { return own(this, RTCPeerConnection).states.gathering; }
        get iceConnectionState() { return own(this, RTCPeerConnection).states.ice; }
        get connectionState() { return own(this, RTCPeerConnection).states.connection; }
        get currentLocalDescription() { return description(own(this, RTCPeerConnection), 'currentLocal'); }
        get currentRemoteDescription() { return description(own(this, RTCPeerConnection), 'currentRemote'); }
        get pendingLocalDescription() { return description(own(this, RTCPeerConnection), 'pendingLocal'); }
        get pendingRemoteDescription() { return description(own(this, RTCPeerConnection), 'pendingRemote'); }
        get localDescription() { return this.pendingLocalDescription || this.currentLocalDescription; }
        get remoteDescription() { return this.pendingRemoteDescription || this.currentRemoteDescription; }
        get canTrickleIceCandidates() {
            const d = this.remoteDescription;
            return d ? /^a=ice-options:.*\btrickle\b/m.test(d.sdp) : null;
        }
        get sctp() { return own(this, RTCPeerConnection).sctp; }

        createOffer(options) {
            return attempt(() => {
                const p = usable(this);
                const o = options || {};
                wantToReceive(this, p, o);
                return chain(p, () => {
                    const sdp = checked(p.native.createOffer(!!o.iceRestart));
                    return inTask(() => ({ type: 'offer', sdp }));
                });
            });
        }
        createAnswer() {
            return attempt(() => {
                const p = usable(this);
                return chain(p, () => {
                    const sdp = checked(p.native.createAnswer());
                    return inTask(() => ({ type: 'answer', sdp }));
                });
            });
        }
        setLocalDescription(init) {
            return attempt(() => {
                const p = usable(this);
                const type = init && init.type;
                if (!missing(type) && !TYPES.includes(type)) throw new TypeError("setLocalDescription: '" + type + "' is not a type");
                const sdp = init && !missing(init.sdp) ? String(init.sdp) : '';
                return chain(p, () => describe(p, p.native.setLocal, type || '', sdp));
            });
        }
        setRemoteDescription(init) {
            return attempt(() => {
                const p = usable(this);
                const type = init && init.type;
                if (!TYPES.includes(type)) throw new TypeError("setRemoteDescription: '" + type + "' is not a type");
                const sdp = missing(init.sdp) ? '' : String(init.sdp);
                return chain(p, () => describe(p, p.native.setRemote, type, sdp));
            });
        }
        addIceCandidate(init) {
            return attempt(() => {
                const p = usable(this);
                const c = init || {};
                const candidate = missing(c.candidate) ? '' : String(c.candidate);
                if (candidate && missing(c.sdpMid) && missing(c.sdpMLineIndex)) {
                    throw new TypeError('addIceCandidate: needs an sdpMid or an sdpMLineIndex');
                }
                const { sdpMid, sdpMLineIndex, usernameFragment } = c;
                return chain(p, () => {
                    checked(p.native.addCandidate(candidate, sdpMid, sdpMLineIndex, usernameFragment || ''));
                    return inTask(() => undefined);
                });
            });
        }
        restartIce() {
            const p = own(this, RTCPeerConnection);
            if (p.closed) return;
            p.native.restartIce();
            updateNeeded(p);
        }

        getConfiguration() {
            const { config } = own(this, RTCPeerConnection);
            return Object.assign({}, config, {
                iceServers: config.iceServers.map((s) => Object.assign({}, s, { urls: s.urls.slice() })),
                certificates: config.certificates.slice(),
            });
        }
        setConfiguration(config) {
            const p = usable(this);
            const c = configured(config);
            const had = p.config.certificates;
            if (c.shown.bundlePolicy !== p.config.bundlePolicy) {
                throw domError('InvalidModificationError', 'setConfiguration: the bundlePolicy stays as it was');
            }
            const given = c.shown.certificates;
            if (given.length && (given.length !== had.length || given.some((one, i) => one !== had[i]))) {
                throw domError('InvalidModificationError', 'setConfiguration: the certificates stay as they were');
            }
            if (c.shown.iceCandidatePoolSize !== p.config.iceCandidatePoolSize && this.localDescription) {
                throw domError('InvalidModificationError', 'setConfiguration: the iceCandidatePoolSize stays after setLocalDescription');
            }
            c.shown.certificates = had;
            p.config = c.shown;
            p.native.setServers(c.servers, c.relayOnly);
        }

        getSenders() { return present(this).filter((t) => !t.last.stopped).map((t) => t.sender); }
        getReceivers() { return present(this).filter((t) => !t.last.stopped).map((t) => t.receiver); }
        getTransceivers() { return present(this).map((t) => t.object); }
        addTrack(track, ...streams) {
            const p = usable(this);
            const { kind } = ownTrack(track).source;
            const ids = idsOf(streams);
            if (this.getSenders().some((s) => s.track === track)) {
                throw domError('InvalidAccessError', 'addTrack: the track is sent already');
            }
            const id = checked(p.native.addTrack(kind, track.id, ids));
            const old = p.transceivers.get(id);
            const t = old || makeTransceiver(p, p.native.transceiver(id), track, null);
            if (old) {
                state.get(t.sender).track = track;
                feed(t);
            }
            updateNeeded(p);
            return t.sender;
        }
        removeTrack(sender) {
            const p = usable(this);
            const s = own(sender, RTCRtpSender);
            if (s.t.p !== p) throw domError('InvalidAccessError', 'removeTrack: the sender is of another connection');
            if (!s.track || entry(s.t).stopping) return;
            s.track = null;
            p.native.removeTrack(s.t.id);
            feed(s.t);
            updateNeeded(p);
        }
        addTransceiver(what, init) {
            const p = usable(this);
            const i = init || {};
            const track = typeof what === 'string' ? null : what;
            const kind = track ? ownTrack(track).source.kind : what;
            if (kind !== 'audio' && kind !== 'video') throw new TypeError("addTransceiver: '" + kind + "' is not a kind of track");
            const direction = i.direction === undefined ? 'sendrecv' : i.direction;
            if (!DIRECTIONS.includes(direction)) throw new TypeError("addTransceiver: '" + direction + "' is not a direction");
            const encodings = encodingsOf(kind, i.sendEncodings);
            const rids = encodings.length > 1 ? encodings.map((e) => e.rid) : [];
            const streams = idsOf(Array.from(i.streams || []));
            const id = checked(p.native.addTransceiver(kind, direction, track ? track.id : '', streams, rids));
            const t = makeTransceiver(p, p.native.transceiver(id), track, encodings);
            updateNeeded(p);
            return t.object;
        }

        createDataChannel(label, init) {
            const p = usable(this);
            if (!arguments.length) throw new TypeError('createDataChannel: needs a label');
            const channel = createChannel(p, label, init);
            updateNeeded(p);
            return channel;
        }

        getStats(selector) {
            const p = own(this, RTCPeerConnection);
            if (missing(selector)) return askStats(p, null, '');
            return attempt(() => {
                ownTrack(selector);
                const found = [];
                for (const t of p.transceivers.values()) {
                    if (t.sender.track === selector) found.push([t, 'outbound-rtp']);
                    if (t.receiver.track === selector) found.push([t, 'inbound-rtp']);
                }
                if (found.length !== 1) throw domError('InvalidAccessError', 'getStats: the track is not sent or received here, or is twice');
                return askStats(p, found[0][0], found[0][1]);
            });
        }

        // The page has asked for it, and is not told of what comes of it.
        close() {
            const p = own(this, RTCPeerConnection);
            if (p.closed) return;
            for (const t of p.transceivers.values()) {
                entry(t);
                halt(t, false);
            }
            closeChannels(p);
            p.applying = false;
            for (const which of DESCRIPTIONS) description(p, which);
            p.closed = true;
            p.states = { gathering: p.states.gathering, ice: 'closed', connection: 'closed' };
            p.native.close();
            closeTransports(p);
            closeStats(p);
            open.delete(p);
            eachFrame(poll, open.size > 0);
        }
    }
    tag(RTCPeerConnection, 'RTCPeerConnection');
    for (const type of ['negotiationneeded', 'icecandidate', 'icecandidateerror', 'signalingstatechange', 'iceconnectionstatechange',
        'icegatheringstatechange', 'connectionstatechange', 'track', 'datachannel']) handler(RTCPeerConnection, type);

    // Those the page may know of.
    function present(object) {
        const p = own(object, RTCPeerConnection);
        if (p.closed) return [];
        return p.applying ? Array.from(p.transceivers.values()) : lookAtTransceivers(p);
    }

    // For a reload.
    N.reset = () => open.clear();

    Object.assign(g, { RTCPeerConnection });
})();
