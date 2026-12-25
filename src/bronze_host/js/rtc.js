// WebRTC (docs/webrtc-api.js): RTCPeerConnection and its family over
// `__bro_rtc` (host_rtc.cpp), which decides and does everything between two
// calls of ours; here are the objects the page holds, their events and
// promises.
//
// A connection's calls are done at once and their promises settle in a
// microtask, after the events that come of them. What the network does is
// asked for once a frame (`next`), and the network wakes the page for it.
(function () {
    'use strict';

    const g = globalThis;
    const M = g.__bro_media;
    const N = g.__bro_rtc;
    const { domError, report, missing, tag, handler } = M.shared;
    const { ownTrack, ownStream, streamClass, take, leave, Source, makeTrack, endTrack, mute, change, eachFrame } = M.capture;
    const {
        state, own, inside, guard, checked, TYPES, MONTH, configured, RTCError, RTCErrorEvent, RTCPeerConnectionIceEvent,
        RTCDataChannelEvent, RTCTrackEvent, RTCSessionDescription, RTCIceCandidate, RTCCertificate,
    } = N.objects;   // js/rtc_objects.js

    const attempt = (fn) => {
        try { return Promise.resolve(fn()); } catch (e) { return Promise.reject(e); }
    };
    const later = (fn) => Promise.resolve().then(fn);
    const never = () => new Promise(() => {});
    const fire = (target, type) => target.dispatchEvent(new Event(type));

    // ---- what is received --------------------------------------------------

    class RemoteSound extends Source {
        constructor(native) {
            super('audio');
            this.native = native;
            this.known = 0;
        }
        // The network's thread puts what it decodes into the sound itself.
        attach(track, sound) {
            this.native.attach(sound);
            return () => this.native.detach(sound);
        }
        look(time) {
            this.native.collect(true);
            const samples = this.native.samples();
            if (!samples.length) return;
            this.give({
                kind: 'audio', timestamp: time - samples.length / 2 / 48000 * 1e6, samples, rate: 48000, channels: 2,
            });
        }
        stopped() { this.native.collect(false); }
        settings() { return { sampleRate: 48000, channelCount: 2 }; }
    }

    class RemotePictures extends Source {
        constructor(native) {
            super('video');
            this.native = native;
            this.known = 0;
            this.again = false;
            this.width = this.height = 0;
        }
        refresh() { this.again = true; }
        look(time) {
            const frame = this.native.picture(time, this.again);
            this.again = false;
            if (!frame) return;
            this.width = frame.displayWidth;
            this.height = frame.displayHeight;
            this.give({ kind: 'video', timestamp: time, frame });
        }
        settings() { return this.width ? { width: this.width, height: this.height } : {}; }
    }

    // ---- transports --------------------------------------------------------

    class RTCDtlsTransport extends EventTarget {
        constructor(key, p, mid) {
            guard(key);
            super();
            state.set(this, { p, mid, state: 'new' });
        }
        get state() { return own(this, RTCDtlsTransport).state; }
    }
    tag(RTCDtlsTransport, 'RTCDtlsTransport');
    handler(RTCDtlsTransport, 'statechange');

    class RTCSctpTransport extends EventTarget {
        constructor(key, p, transport) {
            guard(key);
            super();
            state.set(this, { p, transport, state: 'connecting', most: 65536 });
        }
        get transport() { return own(this, RTCSctpTransport).transport; }
        get state() { return own(this, RTCSctpTransport).state; }
        get maxMessageSize() { return own(this, RTCSctpTransport).most || Infinity; }
        get maxChannels() { return this.state === 'connected' ? 65535 : null; }
    }
    tag(RTCSctpTransport, 'RTCSctpTransport');
    handler(RTCSctpTransport, 'statechange');

    // Those that share a transport share the object.
    function transportOf(p, id, mid) {
        let t = p.transports.get(id);
        if (!t) {
            t = new RTCDtlsTransport(inside, p, mid);
            p.transports.set(id, t);
            state.get(t).state = p.closed ? 'closed' : p.native.transportState(mid);
        }
        state.get(t).mid = mid;
        return t;
    }

    function lookAtTransports(p, tell) {
        const set = (object, value) => {
            const s = state.get(object);
            if (s.state === value || s.state === 'closed') return;
            s.state = value;
            if (tell) fire(object, 'statechange');
        };
        for (const t of p.transports.values()) set(t, p.native.transportState(state.get(t).mid));
        const sctp = p.closed ? null : p.native.sctp();
        if (sctp) {
            const transport = transportOf(p, sctp.transport, sctp.mid);
            if (!p.sctp) p.sctp = new RTCSctpTransport(inside, p, transport);
            state.get(p.sctp).most = sctp.maxMessageSize;
        }
        if (!p.sctp) return;
        const under = p.sctp.transport.state;
        if (p.closed || under === 'closed' || under === 'failed') set(p.sctp, 'closed');
        else if (under === 'connected') set(p.sctp, 'connected');
    }

    // ---- senders, receivers, transceivers ----------------------------------

    // The transceiver as the connection has it, or as it was at its end.
    function entry(t) {
        const e = t.p.closed ? null : t.p.native.transceiver(t.id);
        if (e) t.last = e;
        else t.last = Object.assign({}, t.last, { stopped: true, stopping: true });
        return t.last;
    }

    const sending = (plan) => !!plan && (plan.direction === 'sendrecv' || plan.direction === 'sendonly') && plan.send.length > 0;

    function stopFeeding(s) {
        if (!s.feeding) return;
        const { track, taker, native } = s.feeding;
        s.feeding = null;
        leave(track, taker);
        native.close();
    }

    // The encoder of a sender is there while there is something to be sent and
    // the other end takes it, and is made anew when it is to be another.
    function feed(t) {
        const { p } = t;
        const s = state.get(t.sender);
        const { track } = s;
        const [e] = s.encodings;
        const plan = !p.closed && track && track.readyState === 'live' && e.active ? p.native.plan(t.id) : null;
        let key = '', codec = '';
        if (sending(plan)) {
            codec = t.kind === 'audio' ? 'opus' : plan.send[0].mimeType.split('/')[1].toUpperCase();
            key = [codec, e.maxBitrate || 0, e.scaleResolutionDownBy || 1].join(' ');
        }
        if (s.feeding && (s.feeding.key !== key || s.feeding.track !== track)) stopFeeding(s);
        if (!key || s.feeding) return;
        const native = p.native.sending(t.id, codec, e.maxBitrate || 0, e.scaleResolutionDownBy || 1);
        const taker = t.kind === 'audio'
            ? (what) => native.sound(what.samples, what.timestamp, what.rate, what.channels)
            : (what) => native.picture(what.frame, what.timestamp);
        s.feeding = { key, track, taker, native };
        take(track, taker);
    }

    const capabilities = (kind) => (kind === 'audio' || kind === 'video'
        ? { codecs: N.codecs(kind), headerExtensions: N.extensions().map((uri) => ({ uri })) } : null);

    function parametersOf(t, side) {
        const plan = t.p.closed ? null : t.p.native.plan(t.id);
        return {
            codecs: plan ? plan[side] : [],
            headerExtensions: plan ? plan.extensions : [],
            rtcp: plan ? { cname: plan.cname, reducedSize: plan.reducedSize } : {},
        };
    }

    const numberOr = (v, otherwise, least, what) => {
        if (missing(v)) return otherwise;
        const n = Number(v);
        if (!Number.isFinite(n)) throw new TypeError(what + ' is not a number');
        if (n < least) throw new RangeError(what + ' is less than ' + least);
        return n;
    };
    function encodingOf(kind, from) {
        const e = { active: missing(from.active) ? true : !!from.active };
        const most = numberOr(from.maxBitrate, 0, 0, 'maxBitrate');
        if (most) e.maxBitrate = most;
        if (kind === 'video') e.scaleResolutionDownBy = numberOr(from.scaleResolutionDownBy, 1, 1, 'scaleResolutionDownBy');
        return e;
    }

    class RTCRtpSender {
        constructor(key, t, track, encodings) {
            guard(key);
            // One encoding is sent, whatever is asked for.
            state.set(this, { t, track, feeding: null, encodings: [encodingOf(t.kind, (encodings && encodings[0]) || {})], transaction: '' });
        }
        static getCapabilities(kind) { return capabilities(String(kind)); }
        get track() { return own(this, RTCRtpSender).track; }
        get dtmf() { own(this, RTCRtpSender); return null; }
        get transport() { return transportFor(own(this, RTCRtpSender).t); }
        getParameters() {
            const s = own(this, RTCRtpSender);
            s.transaction = g.crypto.randomUUID();
            const p = parametersOf(s.t, 'send');
            return { transactionId: s.transaction, encodings: s.encodings.map((e) => Object.assign({}, e)), ...p };
        }
        setParameters(parameters) {
            const s = own(this, RTCRtpSender);
            return attempt(() => {
                if (entry(s.t).stopping) throw domError('InvalidStateError', 'setParameters: the transceiver is stopped');
                if (!s.transaction) throw domError('InvalidStateError', 'setParameters: getParameters() has to come first');
                if (!parameters || parameters.transactionId !== s.transaction ||
                    !Array.isArray(parameters.encodings) || parameters.encodings.length !== s.encodings.length) {
                    throw domError('InvalidModificationError', 'setParameters: these are not what getParameters() gave');
                }
                s.encodings = parameters.encodings.map((e) => encodingOf(s.t.kind, e));
                s.transaction = '';
                feed(s.t);
            });
        }
        replaceTrack(track) {
            const s = own(this, RTCRtpSender);
            return attempt(() => {
                const { t } = s;
                if (!missing(track) && ownTrack(track).source.kind !== t.kind) {
                    throw new TypeError('replaceTrack: the track is not of the kind of the sender');
                }
                if (t.p.closed) throw domError('InvalidStateError', 'replaceTrack: the connection is closed');
                if (entry(t).stopping) throw domError('InvalidStateError', 'replaceTrack: the transceiver is stopped');
                s.track = missing(track) ? null : track;
                t.p.native.replaceTrack(t.id, s.track ? s.track.id : '');
                feed(t);
            });
        }
        setStreams(...streams) {
            const { t } = own(this, RTCRtpSender);
            if (t.p.closed) throw domError('InvalidStateError', 'setStreams: the connection is closed');
            t.p.native.setStreams(t.id, idsOf(streams));
            updateNeeded(t.p);
        }
        getStats() {
            const { t } = own(this, RTCRtpSender);
            return stats(t.p, t, 'outbound-rtp');
        }
    }
    tag(RTCRtpSender, 'RTCRtpSender');

    class RTCRtpReceiver {
        constructor(key, t, track) {
            guard(key);
            state.set(this, { t, track, streams: [] });
        }
        static getCapabilities(kind) { return capabilities(String(kind)); }
        get track() { return own(this, RTCRtpReceiver).track; }
        get transport() { return transportFor(own(this, RTCRtpReceiver).t); }
        getParameters() { return parametersOf(own(this, RTCRtpReceiver).t, 'receive'); }
        getStats() {
            const { t } = own(this, RTCRtpReceiver);
            return stats(t.p, t, 'inbound-rtp');
        }
    }
    tag(RTCRtpReceiver, 'RTCRtpReceiver');

    function transportFor(t) {
        const plan = t.p.closed ? null : t.p.native.plan(t.id);
        if (plan) t.transport = transportOf(t.p, plan.transport, t.last.mid || entry(t).mid);
        return t.transport;
    }

    const DIRECTIONS = ['sendrecv', 'sendonly', 'recvonly', 'inactive'];

    class RTCRtpTransceiver {
        constructor(key, t) {
            guard(key);
            state.set(this, t);
        }
        get mid() { return entry(own(this, RTCRtpTransceiver)).mid; }
        get sender() { return own(this, RTCRtpTransceiver).sender; }
        get receiver() { return own(this, RTCRtpTransceiver).receiver; }
        get direction() {
            const e = entry(own(this, RTCRtpTransceiver));
            return e.stopping ? 'stopped' : e.direction;
        }
        set direction(v) {
            const t = own(this, RTCRtpTransceiver);
            if (!DIRECTIONS.includes(v)) throw new TypeError("direction: '" + v + "' is none of " + DIRECTIONS.join(', '));
            if (entry(t).stopping) throw domError('InvalidStateError', 'direction: the transceiver is stopped');
            t.p.native.setDirection(t.id, v);
            updateNeeded(t.p);
        }
        get currentDirection() {
            const e = entry(own(this, RTCRtpTransceiver));
            return e.stopped ? 'stopped' : e.currentDirection;
        }
        stop() {
            const t = own(this, RTCRtpTransceiver);
            if (t.p.closed) throw domError('InvalidStateError', 'stop: the connection is closed');
            if (entry(t).stopping) return;
            t.p.native.stop(t.id);
            halt(t, true);
            updateNeeded(t.p);
        }
        setCodecPreferences(codecs) {
            const t = own(this, RTCRtpTransceiver);
            if (!t.p.native.setCodecs(t.id, Array.from(codecs))) {
                throw domError('InvalidModificationError', 'setCodecPreferences: one of the codecs is not among the capabilities');
            }
        }
    }
    tag(RTCRtpTransceiver, 'RTCRtpTransceiver');

    // Nothing more is sent or received through it.
    function halt(t, tell) {
        stopFeeding(state.get(t.sender));
        endTrack(ownTrack(t.receiver.track), tell);
    }

    function makeTransceiver(p, e, track, encodings) {
        const native = p.native.receiver(e.id);
        const source = e.kind === 'video' ? new RemotePictures(native) : new RemoteSound(native);
        const t = { p, id: e.id, kind: e.kind, last: e, source, transport: null, sender: null, receiver: null, object: null };
        const received = makeTrack(M.capture.MediaStreamTrack, source, 'remote ' + e.kind);
        ownTrack(received).muted = true;
        t.sender = new RTCRtpSender(inside, t, track, encodings);
        t.receiver = new RTCRtpReceiver(inside, t, received);
        t.object = new RTCRtpTransceiver(inside, t);
        p.transceivers.set(e.id, t);
        return t;
    }

    // Makes the transceivers the page sees those the connection has.
    function lookAtTransceivers(p) {
        const all = p.native.transceivers();
        for (const e of all) {
            const t = p.transceivers.get(e.id);
            if (!t) {
                makeTransceiver(p, e, null, null);
                continue;
            }
            t.last = e;
            if (e.stopped) halt(t, true);
        }
        return all.filter((e) => !e.stopped).map((e) => p.transceivers.get(e.id));
    }

    // ---- data channels -----------------------------------------------------

    const smallest = (v, what) => {
        const n = Number(v);
        if (!(n >= 0 && n <= 65535)) throw new TypeError(what + ' has to be from 0 to 65535');
        return Math.trunc(n);
    };

    class RTCDataChannel extends EventTarget {
        constructor(key, c) {
            guard(key);
            super();
            state.set(this, c);
            c.object = this;
        }
        get label() { return own(this, RTCDataChannel).label; }
        get protocol() { return own(this, RTCDataChannel).protocol; }
        get ordered() { return own(this, RTCDataChannel).ordered; }
        get maxPacketLifeTime() { return own(this, RTCDataChannel).maxPacketLifeTime; }
        get maxRetransmits() { return own(this, RTCDataChannel).maxRetransmits; }
        get negotiated() { return own(this, RTCDataChannel).negotiated; }
        get id() { return own(this, RTCDataChannel).stream; }
        get readyState() { return own(this, RTCDataChannel).state; }
        get priority() { return own(this, RTCDataChannel).priority; }
        get bufferedAmount() { return amountOf(own(this, RTCDataChannel)); }
        get bufferedAmountLowThreshold() { return own(this, RTCDataChannel).threshold; }
        set bufferedAmountLowThreshold(v) {
            const c = own(this, RTCDataChannel);
            c.threshold = Math.max(0, Math.trunc(Number(v)) || 0);
            if (!c.p.closed) c.p.native.setThreshold(c.id, c.threshold);
        }
        get binaryType() { return own(this, RTCDataChannel).binary; }
        set binaryType(v) {
            const c = own(this, RTCDataChannel);
            if (v === 'blob' || v === 'arraybuffer') c.binary = v;
        }
        send(data) {
            const c = own(this, RTCDataChannel);
            if (c.state !== 'open') throw domError('InvalidStateError', 'send: the channel is ' + c.state);
            const isBlob = typeof g.Blob === 'function' && data instanceof g.Blob;
            const isBytes = data instanceof ArrayBuffer || ArrayBuffer.isView(data);
            const what = isBlob || isBytes ? data : String(data);
            if (!isBlob && !c.waiting.length) return sendNow(c, what);
            // A blob has to be read first, and what comes after it waits for it.
            const item = {
                data: isBytes ? new Uint8Array(ArrayBuffer.isView(data)
                    ? data.buffer.slice(data.byteOffset, data.byteOffset + data.byteLength) : data.slice(0)) : what,
                size: isBlob ? data.size : isBytes ? data.byteLength : new g.TextEncoder().encode(what).length,
            };
            c.waiting.push(item);
            if (!isBlob) return;
            item.data = null;
            data.arrayBuffer().then((bytes) => { item.data = new Uint8Array(bytes); }, (e) => {
                report(e);
                c.waiting.splice(c.waiting.indexOf(item), 1);
            }).then(() => sendWaiting(c));
        }
        close() {
            const c = own(this, RTCDataChannel);
            if (c.state === 'closing' || c.state === 'closed') return;
            c.state = 'closing';
            if (!c.waiting.length) c.p.native.closeChannel(c.id);
        }
    }
    tag(RTCDataChannel, 'RTCDataChannel');
    for (const type of ['open', 'message', 'bufferedamountlow', 'error', 'closing', 'close']) handler(RTCDataChannel, type);

    function amountOf(c) {
        if (c.state !== 'closed' && !c.p.closed) c.amount = c.p.native.buffered(c.id);
        let waits = 0;
        for (const item of c.waiting) waits += item.size;
        return c.amount + waits;
    }

    function sendNow(c, data) {
        const r = c.p.native.send(c.id, data);
        if (r === 1) throw new TypeError('send: the message is larger than the other end takes');
        if (r === 2) throw domError('OperationError', 'send: too much is waiting to be sent');
    }

    function sendWaiting(c) {
        while (c.waiting.length && c.waiting[0].data !== null) {
            const item = c.waiting.shift();
            if (c.state === 'closed' || c.p.closed) continue;
            try { sendNow(c, item.data); } catch (e) { report(e); }
        }
        if (!c.waiting.length && c.state === 'closing' && !c.p.closed) c.p.native.closeChannel(c.id);
    }

    function makeChannel(p, id, from, open) {
        const c = {
            p, id, object: null, label: from.label, protocol: from.protocol, ordered: from.ordered,
            maxPacketLifeTime: from.maxPacketLifeTime, maxRetransmits: from.maxRetransmits, negotiated: !!from.negotiated,
            priority: from.priority || 'low', stream: from.stream, state: open ? 'open' : 'connecting', told: false,
            binary: 'arraybuffer', threshold: 0, amount: 0, waiting: [],
        };
        p.channels.set(id, c);
        ++p.opened;
        return new RTCDataChannel(inside, c);
    }

    function heardOfChannel(p, e) {
        if (e.kind === 'channel') {
            const channel = makeChannel(p, e.id, e, true);
            p.pc.dispatchEvent(new RTCDataChannelEvent('datachannel', { channel }));
            return;
        }
        const c = p.channels.get(e.id);
        if (!c || c.state === 'closed') return;
        if (e.kind === 'open') {
            c.stream = e.stream;
            if (c.told || c.state === 'closing') return;
            c.told = true;
            c.state = 'open';
            fire(c.object, 'open');
        } else if (e.kind === 'message') {
            let data = e.text;
            if (e.bytes) data = c.binary === 'blob' ? new g.Blob([e.bytes]) : e.bytes.buffer;
            c.object.dispatchEvent(new g.MessageEvent('message', { data }));
        } else if (e.kind === 'low') {
            fire(c.object, 'bufferedamountlow');
        } else if (e.kind === 'closing') {
            if (c.state === 'closing') return;
            c.state = 'closing';
            fire(c.object, 'closing');
        } else if (e.kind === 'closed') {
            c.state = 'closed';
            p.channels.delete(e.id);
            ++p.ended;
            if (e.message) {
                const error = new RTCError({ errorDetail: 'data-channel-failure' }, e.message);
                c.object.dispatchEvent(new RTCErrorEvent('error', { error }));
            }
            fire(c.object, 'close');
        }
    }

    // ---- statistics --------------------------------------------------------

    class RTCStatsReport {
        constructor(key, rows) {
            guard(key);
            state.set(this, new Map(rows.map((row) => [row.id, row])));
        }
        get size() { return own(this, RTCStatsReport).size; }
        get(id) { return own(this, RTCStatsReport).get(String(id)); }
        has(id) { return own(this, RTCStatsReport).has(String(id)); }
        keys() { return own(this, RTCStatsReport).keys(); }
        values() { return own(this, RTCStatsReport).values(); }
        entries() { return own(this, RTCStatsReport).entries(); }
        [Symbol.iterator]() { return this.entries(); }
        forEach(fn, self) {
            for (const [id, row] of own(this, RTCStatsReport)) fn.call(self, row, id, this);
        }
    }
    tag(RTCStatsReport, 'RTCStatsReport');

    function reportOf(p, rows, t, type) {
        const timestamp = g.performance.timeOrigin + g.performance.now();
        const mid = t ? entry(t).mid : null;
        const dropped = new Set();
        const kept = [];
        for (const row of rows) {
            if (row.mid !== undefined && t && (row.mid !== mid || row.type !== type)) dropped.add(row.id);
            else kept.push(row);
        }
        const all = kept.filter((row) => !(row.localId && dropped.has(row.localId)));
        for (const row of all) {
            row.timestamp = timestamp;
            if (row.mid === undefined) continue;
            for (const each of p.transceivers.values()) {
                if (each.last.mid !== row.mid) continue;
                const { track } = row.type === 'inbound-rtp' ? each.receiver : each.sender;
                if (track) row.trackIdentifier = track.id;
            }
        }
        if (!t) {
            all.push({ id: 'P', type: 'peer-connection', timestamp, dataChannelsOpened: p.opened, dataChannelsClosed: p.ended });
        }
        return new RTCStatsReport(inside, all);
    }

    function stats(p, t, type) {
        if (p.closed) return Promise.resolve(reportOf(p, [], t, type));
        return new Promise((resolve) => {
            const id = ++p.asked;
            p.stats.set(id, (rows) => resolve(reportOf(p, rows, t, type)));
            p.native.requestStats(id);
        });
    }

    // ---- the connection ----------------------------------------------------

    const open = new Set();

    const idsOf = (streams) => Array.from(new Set(streams.map((s) => ownStream(s).id)));

    function usable(object) {
        const p = own(object, RTCPeerConnection);
        if (p.closed) throw domError('InvalidStateError', 'the connection is closed');
        return p;
    }

    // `negotiationneeded` is told once, while nothing is being negotiated.
    function updateNeeded(p) {
        if (p.closed || p.native.signaling() !== 'stable') return;
        if (!p.native.negotiationNeeded()) {
            p.needed = false;
            return;
        }
        if (p.needed) return;
        p.needed = true;
        g.setTimeout(() => {
            // If not, it is looked at again when all is settled.
            if (p.closed || !p.needed || p.native.signaling() !== 'stable') return;
            if (!p.native.negotiationNeeded()) p.needed = false;
            else fire(p.pc, 'negotiationneeded');
        }, 0);
    }

    function streamNamed(p, id) {
        let stream = p.streams.get(id);
        if (!stream) {
            stream = new (streamClass())();
            ownStream(stream).id = id;
            p.streams.set(id, stream);
        }
        return stream;
    }

    // A description was applied: the page's objects follow, and it is told.
    function applied(p, changes, signaling) {
        if (p.closed) return never();
        lookAtTransceivers(p);
        lookAtTransports(p, false);
        if (p.signaling !== signaling) {
            p.signaling = signaling;
            fire(p.pc, 'signalingstatechange');
            if (p.closed) return never();
        }
        const come = [];
        for (const c of changes.tracks) {
            const t = p.transceivers.get(c.transceiver);
            if (!t) continue;
            const r = state.get(t.receiver);
            const streams = c.added ? c.streams.map((id) => streamNamed(p, id)) : [];
            for (const s of r.streams) if (!streams.includes(s)) change(s, r.track, false);
            r.streams = streams;
            if (c.added) {
                if (c.track && ownTrack(r.track).muted) ownTrack(r.track).id = c.track;
                for (const s of streams) change(s, r.track, true);
                come.push({ receiver: t.receiver, track: r.track, streams, transceiver: t.object });
            } else {
                t.source.known = t.source.native.heard();
                mute(t.source, true);
            }
        }
        for (const id of changes.removed) {
            const t = p.transceivers.get(id);
            if (!t) continue;
            entry(t);
            halt(t, true);
            p.transceivers.delete(id);
        }
        for (const init of come) p.pc.dispatchEvent(new RTCTrackEvent('track', init));
        if (p.closed) return never();
        for (const t of p.transceivers.values()) feed(t);
        if (signaling === 'stable') {
            p.needed = false;
            updateNeeded(p);
        }
        return undefined;
    }

    function describe(p, set, type, sdp) {
        const changes = checked(set.call(p.native, type, sdp));
        const signaling = p.native.signaling();
        return later(() => applied(p, changes, signaling));
    }

    // The same object for as long as the description is the same.
    function description(p, which) {
        const had = p.descriptions[which] || null;
        if (p.closed) return had;
        const d = p.native.description(which);
        if (!d) return p.descriptions[which] = null;
        if (had && had.sdp === d.sdp && had.type === d.type) return had;
        return p.descriptions[which] = new RTCSessionDescription(d);
    }

    // The states as of what was heard last; each change is told.
    function lookAtStates(p) {
        const s = p.native.states();
        const was = p.states;
        p.states = s;
        lookAtTransports(p, true);
        if (s.ice !== was.ice) fire(p.pc, 'iceconnectionstatechange');
        if (s.connection !== was.connection && !p.closed) fire(p.pc, 'connectionstatechange');
        if (s.gathering === was.gathering || p.closed) return;
        fire(p.pc, 'icegatheringstatechange');
        if (s.gathering === 'complete' && !p.closed) p.pc.dispatchEvent(new RTCPeerConnectionIceEvent('icecandidate', { candidate: null }));
    }

    function heard(p, e) {
        if (e.kind === 'candidate') {
            const candidate = new RTCIceCandidate({
                candidate: e.candidate, sdpMid: e.mid, sdpMLineIndex: e.section < 0 ? null : e.section, usernameFragment: e.ufrag,
            });
            p.pc.dispatchEvent(new RTCPeerConnectionIceEvent('icecandidate', { candidate }));
        } else if (e.kind === 'state') {
            lookAtStates(p);
        } else if (e.kind === 'stats') {
            const answer = p.stats.get(e.id);
            p.stats.delete(e.id);
            if (answer) answer(e.rows);
        } else {
            heardOfChannel(p, e);
        }
    }

    function poll(time) {
        for (const p of Array.from(open)) {
            let e;
            while (!p.closed && (e = p.native.next())) {
                try { heard(p, e); } catch (error) { report(error); }
            }
            if (p.closed) continue;
            for (const t of p.transceivers.values()) {
                const { feeding } = state.get(t.sender);
                if (feeding && t.kind === 'video') feeding.native.tick(time);
                if (!ownTrack(t.receiver.track).muted) continue;
                if (t.source.native.heard() > t.source.known) mute(t.source, false);
            }
        }
    }

    class RTCPeerConnection extends EventTarget {
        constructor(config) {
            const c = configured(config);
            super();
            if (!c.shown.certificates.length) {
                c.shown.certificates.push(new RTCCertificate(inside, MONTH));
            }
            const certificate = state.get(c.shown.certificates[0]).native;
            const native = N.open({
                servers: c.servers, relayOnly: c.relayOnly, bundlePolicy: c.shown.bundlePolicy, certificate,
            });
            const p = {
                pc: this, native, config: c.shown, closed: false, needed: false, signaling: 'stable',
                states: { gathering: 'new', ice: 'new', connection: 'new' }, descriptions: {},
                transceivers: new Map(), channels: new Map(), streams: new Map(), transports: new Map(), sctp: null,
                stats: new Map(), asked: 0, opened: 0, ended: 0,
            };
            state.set(this, p);
            open.add(p);
            eachFrame(poll, true);
        }

        static generateCertificate(algorithm) {
            return attempt(() => {
                const a = typeof algorithm === 'string' ? { name: algorithm } : algorithm || {};
                const curve = a.namedCurve === undefined ? 'P-256' : a.namedCurve;
                if (String(a.name).toUpperCase() !== 'ECDSA' || curve !== 'P-256') {
                    throw domError('NotSupportedError', 'generateCertificate: only ECDSA with P-256');
                }
                return new RTCCertificate(inside, numberOr(a.expires, MONTH, 0, 'expires'));
            });
        }

        get signalingState() {
            const p = own(this, RTCPeerConnection);
            return p.closed ? 'closed' : p.native.signaling();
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
                for (const [key, kind] of [['offerToReceiveAudio', 'audio'], ['offerToReceiveVideo', 'video']]) {
                    if (!o[key]) continue;
                    const has = lookAtTransceivers(p).some((t) => t.kind === kind && /recv/.test(t.last.direction));
                    if (!has) this.addTransceiver(kind, { direction: 'recvonly' });
                }
                const sdp = checked(p.native.createOffer(!!o.iceRestart));
                return later(() => (p.closed ? never() : { type: 'offer', sdp }));
            });
        }
        createAnswer() {
            return attempt(() => {
                const p = usable(this);
                const sdp = checked(p.native.createAnswer());
                return later(() => (p.closed ? never() : { type: 'answer', sdp }));
            });
        }
        setLocalDescription(init) {
            return attempt(() => {
                const p = usable(this);
                const type = init && init.type;
                if (!missing(type) && !TYPES.includes(type)) throw new TypeError("setLocalDescription: '" + type + "' is not a type");
                return describe(p, p.native.setLocal, type || '', (init && init.sdp) || '');
            });
        }
        setRemoteDescription(init) {
            return attempt(() => {
                const p = usable(this);
                const type = init && init.type;
                if (!TYPES.includes(type)) throw new TypeError("setRemoteDescription: '" + type + "' is not a type");
                return describe(p, p.native.setRemote, type, init.sdp || '');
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
                checked(p.native.addCandidate(candidate, c.sdpMid, c.sdpMLineIndex, c.usernameFragment || ''));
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
                iceServers: config.iceServers.map((s) => Object.assign({}, s)), certificates: config.certificates.slice(),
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
            c.shown.certificates = had;
            p.config = c.shown;
            p.native.setServers(c.servers, c.relayOnly);
        }

        getSenders() { return this.getTransceivers().map((t) => t.sender); }
        getReceivers() { return this.getTransceivers().map((t) => t.receiver); }
        getTransceivers() {
            const p = own(this, RTCPeerConnection);
            return p.closed ? [] : lookAtTransceivers(p).map((t) => t.object);
        }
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
            const encodings = i.sendEncodings ? Array.from(i.sendEncodings) : null;
            if (encodings) for (const e of encodings) encodingOf(kind, e);   // throws what is to be thrown
            const id = checked(p.native.addTransceiver(kind, direction, track ? track.id : '', idsOf(Array.from(i.streams || []))));
            const t = makeTransceiver(p, p.native.transceiver(id), track, encodings);
            updateNeeded(p);
            return t.object;
        }

        createDataChannel(label, init) {
            const p = usable(this);
            const i = init || {};
            const encoder = new g.TextEncoder();
            const from = {
                label: String(label), protocol: missing(i.protocol) ? '' : String(i.protocol),
                ordered: i.ordered === undefined ? true : !!i.ordered,
                maxPacketLifeTime: missing(i.maxPacketLifeTime) ? null : smallest(i.maxPacketLifeTime, 'maxPacketLifeTime'),
                maxRetransmits: missing(i.maxRetransmits) ? null : smallest(i.maxRetransmits, 'maxRetransmits'),
                negotiated: !!i.negotiated, priority: i.priority, stream: null,
            };
            if (encoder.encode(from.label).length > 65535 || encoder.encode(from.protocol).length > 65535) {
                throw new TypeError('createDataChannel: the label or the protocol is too long');
            }
            if (from.maxPacketLifeTime !== null && from.maxRetransmits !== null) {
                throw new TypeError('createDataChannel: only one of maxPacketLifeTime and maxRetransmits');
            }
            if (from.negotiated) {
                if (missing(i.id)) throw new TypeError('createDataChannel: a negotiated channel needs an id');
                from.stream = smallest(i.id, 'id');
                if (from.stream === 65535) throw new TypeError('createDataChannel: 65535 is not an id');
                for (const c of p.channels.values()) {
                    if (c.stream === from.stream) throw domError('OperationError', 'createDataChannel: the id is taken');
                }
            }
            const id = checked(p.native.createChannel(Object.assign({}, from, { id: from.stream })));
            const channel = makeChannel(p, id, from, false);
            updateNeeded(p);
            return channel;
        }

        getStats(selector) {
            const p = own(this, RTCPeerConnection);
            if (missing(selector)) return stats(p, null, '');
            return attempt(() => {
                const found = [];
                for (const t of p.transceivers.values()) {
                    if (t.sender.track === selector) found.push([t, 'outbound-rtp']);
                    if (t.receiver.track === selector) found.push([t, 'inbound-rtp']);
                }
                if (found.length !== 1) throw domError('InvalidAccessError', 'getStats: the track is not sent or received here, or is twice');
                return stats(p, found[0][0], found[0][1]);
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
            for (const c of p.channels.values()) {
                amountOf(c);
                c.state = 'closed';
            }
            for (const which of ['currentLocal', 'currentRemote', 'pendingLocal', 'pendingRemote']) description(p, which);
            p.closed = true;
            p.states = { gathering: p.states.gathering, ice: 'closed', connection: 'closed' };
            p.native.close();
            for (const t of p.transports.values()) state.get(t).state = 'closed';
            if (p.sctp) state.get(p.sctp).state = 'closed';
            const asked = Array.from(p.stats.values());
            p.stats.clear();
            for (const answer of asked) answer([]);
            open.delete(p);
            eachFrame(poll, open.size > 0);
        }
    }
    tag(RTCPeerConnection, 'RTCPeerConnection');
    for (const type of ['negotiationneeded', 'icecandidate', 'icecandidateerror', 'signalingstatechange', 'iceconnectionstatechange',
        'icegatheringstatechange', 'connectionstatechange', 'track', 'datachannel']) handler(RTCPeerConnection, type);

    // For a reload.
    N.reset = () => open.clear();

    Object.assign(g, {
        RTCPeerConnection, RTCDataChannel, RTCRtpSender, RTCRtpReceiver, RTCRtpTransceiver, RTCDtlsTransport,
        RTCSctpTransport, RTCStatsReport,
    });
})();
