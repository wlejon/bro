// Encoded frames through a worker's hands: RTCRtpScriptTransform of a page,
// what a worker has of it, and the frames, which both have. It is run in both,
// over `__bro_rtc_transform` (host_rtc_transform.cpp):
//   make()                              a tap, of one sender or receiver
//   post(worker, tap, data, transfer)   false when that is no Worker
// and gives back `begin(tap, data)`, the event for a worker that got one, and
// `pump()`, which a worker's loop calls.
//
// js/rtc_media.js, which has the senders and receivers, takes `use` from here.
(function () {
    'use strict';

    const g = globalThis;
    const N = g.__bro_rtc_transform;
    const M = g.__bro_media;

    const state = new WeakMap();   // of each object given out
    const domError = (name, message) => new g.DOMException(message, name);
    const missing = (v) => v === undefined || v === null;
    function own(object, C) {
        const s = state.get(object);
        if (!s || !(object instanceof C)) throw new TypeError('Illegal invocation');
        return s;
    }
    function tag(C, name) {
        Object.defineProperty(C, 'name', { value: name, configurable: true });
        Object.defineProperty(C.prototype, Symbol.toStringTag, { value: name, configurable: true });
        return C;
    }

    // ---- the frames --------------------------------------------------------

    // Of an ArrayBuffer of any window, and of nothing else.
    const lengthOf = Object.getOwnPropertyDescriptor(ArrayBuffer.prototype, 'byteLength').get;
    function plainBuffer(v) {
        try { lengthOf.call(v); } catch (e) { throw new TypeError('data: needs an ArrayBuffer'); }
        if (v.resizable) throw new TypeError('data: a resizable ArrayBuffer is not taken');
        return v;
    }

    const number = (v, key) => {
        const n = Number(v);
        if (!Number.isFinite(n)) throw new TypeError(key + ' is not a number');
        return n;
    };
    const numbers = (v, key) => Array.from(v, (n) => number(n, key));
    const COMMON = {
        synchronizationSource: number, payloadType: number, contributingSources: numbers, rtpTimestamp: number,
        receiveTime: number, captureTime: number, senderCaptureTimeOffset: number, mimeType: (v) => String(v),
    };
    const PICTURE = {
        ...COMMON, frameId: number, dependencies: numbers, width: number, height: number, spatialIndex: number,
        temporalIndex: number, timestamp: number,
    };
    const SOUND = { ...COMMON, sequenceNumber: number, audioLevel: number };

    // Those of `from` that there are, over what `to` has.
    function describe(to, from, fields) {
        for (const key of Object.keys(fields)) if (from[key] !== undefined) to[key] = fields[key](from[key], key);
        return to;
    }

    // Its lists are the only things in it that can be changed.
    function metadataOf(s) {
        const copy = Object.assign({}, s.metadata);
        for (const key of ['contributingSources', 'dependencies']) if (copy[key]) copy[key] = copy[key].slice();
        return copy;
    }

    // { type, data, metadata }, and of one that came from a tap its { tap, id }.
    function copyOf(s, what) {
        if (s.data.detached) throw domError('DataCloneError', what + ': its data is detached');
        return { type: s.type, data: s.data.slice(0), metadata: metadataOf(s) };
    }

    function frameClass(name, fields) {
        const C = tag(class {
            constructor(original, options) {
                const s = copyOf(own(original, C), name);
                if (!missing(options) && !missing(options.metadata)) describe(s.metadata, options.metadata, fields);
                state.set(this, s);
            }
            get data() { return own(this, C).data; }
            set data(v) { own(this, C).data = plainBuffer(v); }
            get timestamp() { return own(this, C).metadata.rtpTimestamp; }
            getMetadata() { return metadataOf(own(this, C)); }
            toString() { return '[object ' + name + ']'; }
        }, name);
        return C;
    }
    const RTCEncodedVideoFrame = frameClass('RTCEncodedVideoFrame', PICTURE);
    const RTCEncodedAudioFrame = frameClass('RTCEncodedAudioFrame', SOUND);
    Object.defineProperty(RTCEncodedVideoFrame.prototype, 'type', {
        get() { return own(this, RTCEncodedVideoFrame).type; }, enumerable: true, configurable: true,
    });
    const FRAMES = { RTCEncodedVideoFrame, RTCEncodedAudioFrame };

    function made(C, s) {
        const frame = Object.create(C.prototype);
        state.set(frame, s);
        return frame;
    }

    // In a message (host_worker_msg.cpp), which copies or moves the buffer.
    if (M && M.packMedia) {
        const { packMedia, unpackMedia, closeMedia } = M;
        const isFrame = (v) => v instanceof RTCEncodedVideoFrame || v instanceof RTCEncodedAudioFrame;
        M.packMedia = (object) => {
            if (!isFrame(object)) return packMedia(object);
            const { type, data, metadata } = state.get(object);
            if (data.detached) throw domError('DataCloneError', object[Symbol.toStringTag] + ': its data is detached');
            return { of: object[Symbol.toStringTag], type, data, metadata };
        };
        M.unpackMedia = (packed) => {
            const C = Object.hasOwn(FRAMES, packed.of) ? FRAMES[packed.of] : null;
            return C ? made(C, { type: packed.type, data: packed.data, metadata: packed.metadata }) : unpackMedia(packed);
        };
        M.closeMedia = (object) => { if (!isFrame(object)) closeMedia(object); };
    }

    // In a clone within the realm, which waits here between being written and read.
    if (g.__brokitPlatformObjects) {
        const waiting = new Map();
        let ticket = 0;
        for (const [name, C] of Object.entries(FRAMES)) {
            g.__brokitPlatformObjects.register({
                name,
                prototype: C.prototype,
                is: (v) => v instanceof C && state.has(v),
                write(v) {
                    waiting.set(++ticket, copyOf(state.get(v), name));
                    if (waiting.size > 64) waiting.delete(waiting.keys().next().value);   // nobody came for it
                    return String(ticket);
                },
                read(text) {
                    const s = waiting.get(Number(text));
                    waiting.delete(Number(text));
                    if (!s) throw domError('DataCloneError', 'an ' + name + ' is not stored');
                    return made(C, s);
                },
            });
        }
    }

    // ---- in the worker -----------------------------------------------------

    const inside = Symbol('inside');
    const MOST_WAITING = 32;        // frames in the readable
    const live = new Set();         // the transformers with a readable to fill

    // One frame of the tap's as the script sees it.
    function frameOf(t, f) {
        const metadata = {
            synchronizationSource: f.ssrc, payloadType: f.payloadType, contributingSources: f.csrcs, rtpTimestamp: f.timestamp,
        };
        if (f.age !== undefined) metadata.receiveTime = g.performance.now() - f.age;
        else metadata.captureTime = f.captured + t.origin - g.performance.timeOrigin;
        metadata.mimeType = f.mimeType;
        for (const key of ['sequenceNumber', 'frameId', 'dependencies', 'width', 'height', 'spatialIndex', 'temporalIndex']) {
            if (f[key] !== undefined) metadata[key] = f[key];
        }
        const s = { type: undefined, data: f.data, metadata, tap: t.tap, id: f.id };
        if (!f.video) return made(RTCEncodedAudioFrame, s);
        s.type = f.key ? 'key' : 'delta';
        return made(RTCEncodedVideoFrame, s);
    }

    function fill(t) {
        while (t.controller.desiredSize > 0) {
            const f = t.tap.take();
            if (!f) return;
            // Who waits for a key frame hears of it just before it is there.
            if (f.key && f.video) {
                const heard = t.asked.filter((a) => a.encoding === f.encoding);
                t.asked = t.asked.filter((a) => a.encoding !== f.encoding);
                for (const a of heard) a.resolve();
            }
            t.controller.enqueue(frameOf(t, f));
        }
    }

    function write(t, frame) {
        const s = state.get(frame);
        if (!(frame instanceof RTCEncodedVideoFrame || frame instanceof RTCEncodedAudioFrame) || !s) {
            throw new TypeError('RTCRtpScriptTransformer: only encoded frames can be written');
        }
        // Its own alone, each once, and with something in it.
        if (s.tap !== t.tap || s.data.detached) return;
        s.tap = null;
        if (s.data.byteLength) t.tap.write(s.id, s.data);
        s.data.transfer(0);
    }

    class RTCRtpScriptTransformer {
        constructor(key, tap, options, origin) {
            if (key !== inside) throw new TypeError('Illegal constructor');
            const t = { tap, options, origin, asked: [], controller: null, readable: null, writable: null };
            t.readable = new g.ReadableStream({
                start(controller) { t.controller = controller; },
                pull() { fill(t); },
                cancel() { live.delete(t); },
            }, { highWaterMark: MOST_WAITING });
            t.writable = new g.WritableStream({ write(frame) { write(t, frame); } });
            state.set(this, t);
            live.add(t);
        }
        get readable() { return own(this, RTCRtpScriptTransformer).readable; }
        get writable() { return own(this, RTCRtpScriptTransformer).writable; }
        get options() { return own(this, RTCRtpScriptTransformer).options; }

        // Undefined, once the key frame is about to be read.
        async generateKeyFrame(rid) {
            const t = own(this, RTCRtpScriptTransformer);
            if (t.tap.side() !== 'sender' || !t.tap.video() || !t.tap.attached()) {
                throw domError('InvalidStateError', 'generateKeyFrame: this is not of a sender of pictures');
            }
            if (rid !== undefined && !/^[A-Za-z0-9]{1,255}$/.test(String(rid))) {
                throw new TypeError('generateKeyFrame: a rid is made of letters and digits');
            }
            const encoding = t.tap.askKey(rid === undefined ? undefined : String(rid));
            if (encoding < 0) throw domError('NotFoundError', "generateKeyFrame: there is no encoding '" + rid + "'");
            await new Promise((resolve) => { t.asked.push({ encoding, resolve }); });
        }
        async sendKeyFrameRequest() {
            const t = own(this, RTCRtpScriptTransformer);
            if (t.tap.side() !== 'receiver' || !t.tap.video() || !t.tap.attached()) {
                throw domError('InvalidStateError', 'sendKeyFrameRequest: this is not of a receiver of pictures');
            }
            t.tap.askKey(undefined);
        }
    }
    tag(RTCRtpScriptTransformer, 'RTCRtpScriptTransformer');

    class RTCTransformEvent extends Event {
        constructor(key, transformer) {
            if (key !== inside) throw new TypeError('Illegal constructor');
            super('rtctransform');
            state.set(this, transformer);
        }
        get transformer() { return own(this, RTCTransformEvent); }
    }
    tag(RTCTransformEvent, 'RTCTransformEvent');

    N.begin = (tap, data) => new RTCTransformEvent(inside, new RTCRtpScriptTransformer(inside, tap, data.options, data.origin));
    N.pump = () => { for (const t of live) fill(t); };

    // ---- on the page -------------------------------------------------------

    class RTCRtpScriptTransform {
        constructor(worker, options, transfer) {
            const tap = N.make();
            const data = { options, origin: g.performance.timeOrigin };
            if (!N.post(worker, tap, data, missing(transfer) ? [] : Array.from(transfer))) {
                throw new TypeError('RTCRtpScriptTransform: needs a Worker');
            }
            state.set(this, { tap, user: null });
        }
    }
    tag(RTCRtpScriptTransform, 'RTCRtpScriptTransform');

    // What `user`, a sender or a receiver, has as its transform from now on:
    // `v`, checked, instead of `now`. `give(tap or null)` is called on a change.
    function use(user, now, v, give) {
        if (missing(v)) {
            if (now) give(null);
            return null;
        }
        const s = own(v, RTCRtpScriptTransform);
        if (s.user && s.user !== user) throw domError('InvalidStateError', 'transform: it is, or was, in use elsewhere');
        s.user = user;
        if (v !== now) give(s.tap);
        return v;
    }
    N.use = use;

    Object.assign(g, FRAMES);
    if (N.worker) Object.assign(g, { RTCRtpScriptTransformer, RTCTransformEvent });
    else g.RTCRtpScriptTransform = RTCRtpScriptTransform;
})();
