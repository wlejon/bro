// Sound and pictures of a connection: RTCRtpSender, RTCRtpReceiver,
// RTCRtpTransceiver, and what feeds the encoders and the received tracks.
// js/rtc_connection.js has what is here from `__bro_rtc.objects`.
//
// Of the connection `p` it uses `p.native`, and what js/rtc_connection.js puts
// there: p.chain(run), p.changed() (something may have to be negotiated) and
// p.report(t, type), of getStats().
(function () {
    'use strict';

    const g = globalThis;
    const M = g.__bro_media;
    const N = g.__bro_rtc;
    const { domError, missing, tag } = M.shared;
    const { ownTrack, ownStream, take, leave, Source, makeTrack, endTrack } = M.capture;
    const { state, own, guard, inside, inTask, transportOf, RTCDTMFSender } = N.objects;
    const useTransform = g.__bro_rtc_transform.use;

    const attempt = (fn) => {
        try { return Promise.resolve(fn()); } catch (e) { return Promise.reject(e); }
    };
    const idsOf = (streams) => Array.from(new Set(streams.map((s) => ownStream(s).id)));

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

    // ---- codecs ------------------------------------------------------------

    // Those that only accompany another one.
    const HELPER = /\/(rtx|red|ulpfec|flexfec-03|CN|telephone-event)$/i;

    const sameCodec = (a, b) => String(a.mimeType).toLowerCase() === String(b.mimeType).toLowerCase() &&
        a.clockRate === b.clockRate && a.channels === b.channels && (a.sdpFmtpLine || '') === (b.sdpFmtpLine || '');

    function codecShown(c) {
        const shown = { mimeType: c.mimeType, clockRate: c.clockRate };
        if (c.channels !== undefined) shown.channels = c.channels;
        if (c.sdpFmtpLine !== undefined) shown.sdpFmtpLine = c.sdpFmtpLine;
        return shown;
    }

    // `sending`: without those that are only understood.
    const capabilities = (kind, sending) => (kind === 'audio' || kind === 'video'
        ? { codecs: N.codecs(kind, sending), headerExtensions: N.extensions(kind, sending).map((uri) => ({ uri })) } : null);

    // ---- encodings ---------------------------------------------------------

    const WEIGHTS = { 'very-low': 0.5, low: 1, medium: 2, high: 4 };
    const MOST_ENCODINGS = 4;

    const numberOr = (v, otherwise, least, what) => {
        if (missing(v)) return otherwise;
        const n = Number(v);
        if (!Number.isFinite(n)) throw new TypeError(what + ' is not a number');
        if (n < least) throw new RangeError(what + ' is less than ' + least);
        return n;
    };

    // `codecs`: what may be asked for; `refusal`: the error's name if it is not among them.
    function encodingOf(kind, from, codecs, refusal) {
        const e = { active: missing(from.active) ? true : !!from.active };
        if (!missing(from.rid)) e.rid = String(from.rid);
        const most = numberOr(from.maxBitrate, 0, 0, 'maxBitrate');
        if (most) e.maxBitrate = most;
        for (const key of ['priority', 'networkPriority']) {
            e[key] = missing(from[key]) ? 'low' : String(from[key]);
            if (!(e[key] in WEIGHTS)) throw new TypeError(key + ": '" + e[key] + "' is none of " + Object.keys(WEIGHTS).join(', '));
        }
        if (!missing(from.codec)) {
            const known = codecs.find((c) => sameCodec(c, from.codec) && !HELPER.test(c.mimeType));
            if (!known) throw domError(refusal, 'codec: ' + from.codec.mimeType + ' is not among those there are');
            e.codec = codecShown(known);
        }
        if (kind !== 'video') return e;
        e.scaleResolutionDownBy = numberOr(from.scaleResolutionDownBy, 1, 1, 'scaleResolutionDownBy');
        const fps = numberOr(from.maxFramerate, null, 0, 'maxFramerate');
        if (fps !== null) e.maxFramerate = fps;
        if (!missing(from.scalabilityMode)) {
            e.scalabilityMode = String(from.scalabilityMode);
            if (!/^L[1-3]T[1-3]$/.test(e.scalabilityMode)) {
                throw domError('OperationError', "scalabilityMode: '" + e.scalabilityMode + "' is none of L1T1 to L3T3");
            }
        }
        return e;
    }

    // Those of addTransceiver, checked and filled in as the standard says.
    function encodingsOf(kind, list) {
        let from = Array.from(list || []);
        if (!from.length) from = [{}];
        const rids = from.filter((e) => !missing(e.rid)).map((e) => String(e.rid));
        if (!rids.every((r) => /^[A-Za-z0-9]{1,255}$/.test(r))) {
            throw new TypeError('sendEncodings: a rid is made of letters and digits');
        }
        if (from.length > 1 && rids.length !== from.length) throw new TypeError('sendEncodings: each of several needs a rid');
        if (new Set(rids).size !== rids.length) throw new TypeError('sendEncodings: a rid is there twice');
        const scaled = from.some((e) => !missing(e.scaleResolutionDownBy));
        const all = from.map((e) => encodingOf(kind, e, N.codecs(kind, true), 'OperationError'))
            .slice(0, kind === 'audio' ? 1 : MOST_ENCODINGS);
        if (all.length === 1) delete all[0].rid;
        else if (!scaled) all.forEach((e, i) => { e.scaleResolutionDownBy = 2 ** (all.length - 1 - i); });
        return all;
    }

    const copyOf = (e) => (e.codec ? Object.assign({}, e, { codec: Object.assign({}, e.codec) }) : Object.assign({}, e));

    // An offer may ask for several encodings where there was one, until it is
    // taken back; what was agreed may leave out some, or the codec of one.
    function settleEncodings(t, signaling) {
        const s = state.get(t.sender);
        const { rids } = entry(t);
        const stable = signaling === 'stable';
        if (s.before && (!rids.length || (!stable && rids.join() !== s.encodings.map((e) => e.rid).join()))) {
            s.encodings = s.before;
            s.before = null;
        }
        if (!stable) {
            if (rids.length > 1 && s.encodings.length === 1 && s.encodings[0].rid === undefined) {
                s.before = s.encodings;
                s.encodings = rids.map((rid, i) => encodingOf('video', { rid, scaleResolutionDownBy: 2 ** (rids.length - 1 - i) }));
            }
            return;
        }
        s.before = null;
        const plan = t.p.native.plan(t.id);
        if (!sending(plan)) return;
        if (s.encodings.length > 1) {
            s.encodings = plan.rids.length ? s.encodings.filter((e) => plan.rids.includes(e.rid)) : s.encodings.slice(0, 1);
        }
        for (const e of s.encodings) if (e.codec && !plan.send.some((c) => sameCodec(c, e.codec))) delete e.codec;
    }

    // ---- what is sent ------------------------------------------------------

    // The transceiver as the connection has it, or as it was at its end.
    function entry(t) {
        const e = t.p.closed ? null : t.p.native.transceiver(t.id);
        if (e) t.last = e.stopped ? Object.assign(e, { direction: 'stopped', currentDirection: 'stopped' }) : e;
        else t.last = Object.assign({}, t.last, { stopped: true, stopping: true, mid: t.p.closed ? t.last.mid : null });
        return t.last;
    }

    const sending = (plan) => !!plan && (plan.direction === 'sendrecv' || plan.direction === 'sendonly') && plan.send.length > 0;

    function stopFeeding(s) {
        if (!s.feeding) return;
        const { track, taker, native, stop } = s.feeding;
        s.feeding = null;
        if (stop) stop();
        leave(track, taker);
        native.close();
    }

    const MUSIC = 64000;   // bit/s from which sound is encoded as music

    const forEncoder = (e) => {
        const layers = /^L(\d)T(\d)$/.exec(e.scalabilityMode || 'L1T1');
        return {
            rid: e.rid, active: e.active && e.maxFramerate !== 0, maxBitrate: e.maxBitrate,
            scaleResolutionDownBy: e.scaleResolutionDownBy, maxFramerate: e.maxFramerate, weight: WEIGHTS[e.priority],
            spatial: Number(layers[1]), temporal: Number(layers[2]),
        };
    };

    // The encoder of a sender is there while there is something to be sent and
    // the other end takes it. It goes on through a change of rates and sizes,
    // and is made anew for another codec.
    function feed(t) {
        const { p } = t;
        const s = state.get(t.sender);
        const { track } = s;
        const live = !p.closed && !t.halted && track && track.readyState === 'live';
        const plan = live ? p.native.plan(t.id) : null;
        const [first] = s.encodings;
        const main = !sending(plan) ? null
            : (first.codec && plan.send.find((c) => sameCodec(c, first.codec))) || plan.send.find((c) => !HELPER.test(c.mimeType));
        const several = main && plan.rids.length && s.encodings.length > 1 ? s.encodings.filter((e) => plan.rids.includes(e.rid)) : s.encodings.slice(0, 1);
        const encodings = main ? several.map(forEncoder) : [];
        let key = '', codec = '';
        if (encodings.some((e) => e.active)) {
            codec = t.kind === 'audio' ? 'opus' : main.mimeType.split('/')[1].toUpperCase();
            key = [codec, t.kind === 'audio' && encodings[0].maxBitrate >= MUSIC, encodings.length].join(' ');
        }
        if (s.feeding && (s.feeding.key !== key || s.feeding.track !== track)) stopFeeding(s);
        if (!key) return;
        const told = JSON.stringify(encodings);
        if (s.feeding) {
            if (s.feeding.told !== told) s.feeding.native.change(encodings);
            s.feeding.told = told;
            return;
        }
        const native = p.native.sending(t.id, codec, encodings);
        // A microphone's sound does not wait for the page's next frame.
        const { source } = ownTrack(track);
        const stop = t.kind === 'audio' && source.send ? source.send(track, native) : null;
        const taker = t.kind === 'audio'
            ? (what) => {
                measure(track, what);
                if (!stop) native.sound(what.samples, what.timestamp, what.rate, what.channels);
            }
            : (what) => {
                measure(track, what);
                native.picture(what.frame, what.timestamp);
            };
        s.feeding = { key, told, track, taker, native, stop };
        take(track, taker);
    }

    // ---- what the tracks that are sent give, for getStats() ----------------

    const measures = new WeakMap();   // MediaStreamTrack -> what it gave
    let measured = 0;

    function measureOf(track) {
        let m = measures.get(track);
        if (!m) {
            m = {
                id: 'S' + ++measured, last: null, level: 0, energy: 0, seconds: 0,
                width: 0, height: 0, frames: 0, times: [],
            };
            measures.set(track, m);
        }
        return m;
    }

    // Several senders of one track are all given the same: it counts once.
    function measure(track, what) {
        const m = measureOf(track);
        if (what.timestamp === m.last) return;
        m.last = what.timestamp;
        if (what.kind === 'video') {
            m.width = what.frame.displayWidth;
            m.height = what.frame.displayHeight;
            m.frames++;
            m.times.push(g.performance.now());
            if (m.times.length > 240) m.times.shift();
            return;
        }
        const { samples, rate, channels } = what;
        if (!samples.length) return;
        let sum = 0;
        for (let i = 0; i < samples.length; i++) sum += samples[i] * samples[i];
        const square = sum / samples.length;
        const seconds = samples.length / channels / rate;
        m.level = Math.min(Math.sqrt(square), 1);
        m.energy += square * seconds;
        m.seconds += seconds;
    }

    // The 'media-source' row of a sender's track, without its timestamp; null without a track.
    function sourceRow(t) {
        const { track } = state.get(t.sender);
        if (!track) return null;
        const m = measureOf(track);
        const row = { id: m.id, type: 'media-source', trackIdentifier: track.id, kind: t.kind };
        if (t.kind === 'audio') {
            return Object.assign(row, { audioLevel: m.level, totalAudioEnergy: m.energy, totalSamplesDuration: m.seconds });
        }
        row.frames = m.frames;
        if (!m.frames) return row;
        const from = g.performance.now() - 1000;
        return Object.assign(row, { width: m.width, height: m.height, framesPerSecond: m.times.filter((at) => at > from).length });
    }

    const planOf = (t) => (t.p.closed ? null : t.p.native.plan(t.id));
    const extensionsOf = (plan) => (plan ? plan.extensions.map(({ uri, id, encrypted }) => ({ uri, id, encrypted })) : []);

    function transportFor(t) {
        const mid = t.p.closed ? null : entry(t).mid;
        const id = mid === null ? 0 : t.p.native.transportId(mid);
        if (id) t.transport = transportOf(t.p, id);
        return t.transport;
    }

    // Whether tones can go out now.
    function canPlay(t) {
        if (t.p.closed || t.p.states.connection !== 'connected' || entry(t).stopping) return false;
        const { track, encodings } = state.get(t.sender);
        if (!track || track.readyState !== 'live' || !encodings[0].active) return false;
        const plan = planOf(t);
        return sending(plan) && plan.send.some((c) => /\/telephone-event$/i.test(c.mimeType));
    }

    class RTCRtpSender {
        constructor(key, t, track, encodings) {
            guard(key);
            const dtmf = t.kind === 'audio'
                ? new RTCDTMFSender(inside, () => canPlay(t), (tone, ms) => t.p.native.tone(t.id, tone, ms)) : null;
            state.set(this, {
                t, track, dtmf, transform: null, feeding: null, encodings: encodings || encodingsOf(t.kind, null),
                before: null,   // the one encoding, while an offer asks for several
                transaction: '', given: '',
            });
        }
        static getCapabilities(kind) { return capabilities(String(kind), true); }
        get track() { return own(this, RTCRtpSender).track; }
        get dtmf() { return own(this, RTCRtpSender).dtmf; }
        get transform() { return own(this, RTCRtpSender).transform; }
        set transform(v) {
            const s = own(this, RTCRtpSender);
            s.transform = useTransform(this, s.transform, v, (tap) => { if (!s.t.p.closed) s.t.p.native.tapSender(s.t.id, tap); });
        }
        get transport() { return transportFor(own(this, RTCRtpSender).t); }
        getParameters() {
            const s = own(this, RTCRtpSender);
            const plan = planOf(s.t);
            const rest = {
                codecs: plan ? plan.send : [], headerExtensions: extensionsOf(plan),
                rtcp: { cname: s.t.cname, reducedSize: !!plan && plan.reducedSize },
            };
            if (!s.transaction) {
                // Good for as long as the task that asked goes on.
                s.transaction = g.crypto.randomUUID();
                s.given = JSON.stringify(rest);
                g.setTimeout(() => { s.transaction = ''; }, 0);
            }
            return { transactionId: s.transaction, encodings: s.encodings.map(copyOf), ...rest };
        }
        setParameters(parameters) {
            const s = own(this, RTCRtpSender);
            return attempt(() => {
                const from = parameters || {};
                for (const key of ['transactionId', 'encodings', 'codecs', 'headerExtensions', 'rtcp']) {
                    if (missing(from[key])) throw new TypeError('setParameters: the `' + key + '` member is required');
                }
                if (entry(s.t).stopping) throw domError('InvalidStateError', 'setParameters: the transceiver is stopped');
                if (!s.transaction) {
                    throw domError('InvalidStateError', 'setParameters: getParameters() has to come right before');
                }
                const list = Array.from(from.encodings);
                const { codecs, headerExtensions, rtcp } = from;
                if (from.transactionId !== s.transaction || list.length !== s.encodings.length ||
                    list.some((e, i) => (missing(e.rid) ? undefined : String(e.rid)) !== s.encodings[i].rid) ||
                    JSON.stringify({ codecs, headerExtensions, rtcp }) !== s.given) {
                    throw domError('InvalidModificationError', 'setParameters: these are not what getParameters() gave');
                }
                const plan = planOf(s.t);
                const known = plan ? plan.send : N.codecs(s.t.kind, true);
                const encodings = list.map((e) => encodingOf(s.t.kind, e, known, 'InvalidModificationError'));
                return inTask(() => {
                    s.transaction = '';
                    s.encodings = encodings;
                    feed(s.t);
                });
            });
        }
        replaceTrack(track) {
            const s = own(this, RTCRtpSender);
            const given = arguments.length;
            return attempt(() => {
                const { t } = s;
                if (!given) throw new TypeError('replaceTrack: needs a track or null');
                if (!missing(track) && ownTrack(track).source.kind !== t.kind) {
                    throw new TypeError('replaceTrack: the track is not of the kind of the sender');
                }
                if (t.p.closed) throw domError('InvalidStateError', 'replaceTrack: the connection is closed');
                return t.p.chain(() => {
                    if (entry(t).stopping) throw domError('InvalidStateError', 'replaceTrack: the transceiver is stopped');
                    return inTask(() => {
                        if (t.p.closed) return;
                        s.track = missing(track) ? null : track;
                        t.p.native.replaceTrack(t.id, s.track ? s.track.id : '');
                        feed(t);
                    });
                });
            });
        }
        setStreams(...streams) {
            const { t } = own(this, RTCRtpSender);
            if (t.p.closed) throw domError('InvalidStateError', 'setStreams: the connection is closed');
            t.p.native.setStreams(t.id, idsOf(streams));
            t.p.changed();
        }
        getStats() {
            const { t } = own(this, RTCRtpSender);
            return t.p.report(t, 'outbound-rtp');
        }
    }
    tag(RTCRtpSender, 'RTCRtpSender');

    // ---- receivers ---------------------------------------------------------

    const MOST_WAIT = 4000;          // ms, of jitterBufferTarget
    const HEARD_WITHIN = 10000;      // ms, of the sources that are told of

    function sourcesOf(receiver, contributing) {
        const { t } = own(receiver, RTCRtpReceiver);
        const time = g.performance.timeOrigin + g.performance.now();
        // [{source, rtpTimestamp, age, audioLevel}], the newest first
        return t.source.native.sources(contributing).filter((s) => s.age <= HEARD_WITHIN).map((s) => {
            const shown = { source: s.source, timestamp: time - s.age, rtpTimestamp: s.rtpTimestamp };
            if (t.kind === 'audio') shown.audioLevel = s.audioLevel;
            return shown;
        });
    }

    class RTCRtpReceiver {
        constructor(key, t, track) {
            guard(key);
            state.set(this, { t, track, streams: [], receiving: false, target: null, transform: null });
        }
        static getCapabilities(kind) { return capabilities(String(kind), false); }
        get track() { return own(this, RTCRtpReceiver).track; }
        get transport() { return transportFor(own(this, RTCRtpReceiver).t); }
        get transform() { return own(this, RTCRtpReceiver).transform; }
        set transform(v) {
            const r = own(this, RTCRtpReceiver);
            r.transform = useTransform(this, r.transform, v, (tap) => { if (!r.t.p.closed) r.t.p.native.tapReceiver(r.t.id, tap); });
        }
        get jitterBufferTarget() { return own(this, RTCRtpReceiver).target; }
        set jitterBufferTarget(v) {
            const r = own(this, RTCRtpReceiver);
            const target = missing(v) ? null : Number(v);
            if (target !== null && !Number.isFinite(target)) throw new TypeError('jitterBufferTarget is not a number');
            if (target !== null && (target < 0 || target > MOST_WAIT)) {
                throw new RangeError('jitterBufferTarget has to be from 0 to ' + MOST_WAIT);
            }
            r.target = target;
            r.t.source.native.setTarget(target || 0);
        }
        getParameters() {
            const plan = planOf(own(this, RTCRtpReceiver).t);
            return {
                codecs: plan ? plan.receive : [], headerExtensions: extensionsOf(plan),
                rtcp: { reducedSize: !!plan && plan.reducedSize },
            };
        }
        getSynchronizationSources() { return sourcesOf(this, false); }
        getContributingSources() { return sourcesOf(this, true); }
        getStats() {
            const { t } = own(this, RTCRtpReceiver);
            return t.p.report(t, 'inbound-rtp');
        }
    }
    tag(RTCRtpReceiver, 'RTCRtpReceiver');

    // ---- transceivers ------------------------------------------------------

    const DIRECTIONS = ['sendrecv', 'sendonly', 'recvonly', 'inactive'];

    // [{uri, direction}], as this one offers them.
    function extensionsWanted(t) {
        if (!t.p.closed) {
            const now = t.p.native.extensionsOf(t.id);
            if (now) t.extensions = now;
        }
        return t.extensions.map((e) => Object.assign({}, e));
    }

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
            t.p.changed();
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
            t.p.changed();
        }
        // None for all of them, in the usual order.
        setCodecPreferences(codecs) {
            const t = own(this, RTCRtpTransceiver);
            const known = N.codecs(t.kind, false), wanted = [];
            for (const c of Array.from(codecs)) {
                const one = known.find((k) => sameCodec(k, c));
                if (!one) throw domError('InvalidModificationError', 'setCodecPreferences: one of the codecs is not among the capabilities');
                if (!wanted.includes(one)) wanted.push(one);
            }
            if (wanted.length && wanted.every((c) => HELPER.test(c.mimeType))) {
                throw domError('InvalidModificationError', 'setCodecPreferences: these only accompany another codec');
            }
            if (!t.p.closed) t.p.native.setCodecs(t.id, wanted);
        }
        getHeaderExtensionsToNegotiate() { return extensionsWanted(own(this, RTCRtpTransceiver)); }
        setHeaderExtensionsToNegotiate(list) {
            const t = own(this, RTCRtpTransceiver);
            const known = extensionsWanted(t);
            const wanted = Array.from(list, (e) => {
                if (!e || missing(e.uri) || missing(e.direction) || !e.uri || !e.direction) {
                    throw new TypeError('setHeaderExtensionsToNegotiate: each needs a uri and a direction');
                }
                if (e.direction !== 'stopped' && !DIRECTIONS.includes(e.direction)) {
                    throw new TypeError("setHeaderExtensionsToNegotiate: '" + e.direction + "' is not a direction");
                }
                return { uri: String(e.uri), direction: e.direction };
            });
            if (wanted.length !== known.length || wanted.some((e, i) => e.uri !== known[i].uri)) {
                throw domError('InvalidModificationError', 'setHeaderExtensionsToNegotiate: these are not the ones there are');
            }
            // Without the name of its section a packet finds no way.
            if (wanted.some((e) => /:sdes:mid$/.test(e.uri) && e.direction !== 'sendrecv')) {
                throw domError('InvalidModificationError', 'setHeaderExtensionsToNegotiate: that of the mid cannot be left out');
            }
            if (!t.p.closed) t.p.native.setExtensions(t.id, wanted.map((e) => e.direction));
        }
        getNegotiatedHeaderExtensions() {
            const t = own(this, RTCRtpTransceiver);
            const plan = planOf(t);
            const agreed = new Map(plan ? plan.extensions.map((e) => [e.uri, e.direction]) : []);
            return extensionsWanted(t).map(({ uri }) => ({ uri, direction: agreed.get(uri) || 'stopped' }));
        }
    }
    tag(RTCRtpTransceiver, 'RTCRtpTransceiver');

    // Nothing more is sent or received through it.
    function halt(t, tell) {
        stopFeeding(state.get(t.sender));
        const track = ownTrack(t.receiver.track);
        if (!tell) endTrack(track, false);
        else if (!t.halted) g.setTimeout(() => endTrack(track, true), 0);
        t.halted = true;
    }

    function makeTransceiver(p, e, track, encodings) {
        const native = p.native.receiver(e.id);
        const source = e.kind === 'video' ? new RemotePictures(native) : new RemoteSound(native);
        const t = {
            p, id: e.id, kind: e.kind, last: e, source, transport: null, halted: false, cname: p.native.cname(), extensions: [],
            sender: null, receiver: null, object: null,
        };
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
        return p.native.transceivers().map((e) => {
            const t = p.transceivers.get(e.id) || makeTransceiver(p, e, null, null);
            if (entry(t).stopped) halt(t, true);
            return t;
        });
    }

    Object.assign(N.objects, {
        idsOf, encodingsOf, settleEncodings, entry, feed, halt, transportFor, makeTransceiver, lookAtTransceivers, DIRECTIONS,
        sourceRow, RTCRtpSender,
    });
    Object.assign(g, { RTCRtpSender, RTCRtpReceiver, RTCRtpTransceiver });
})();
