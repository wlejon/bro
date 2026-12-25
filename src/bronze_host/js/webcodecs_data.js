// WebCodecs' data (docs/webcodecs-api.js): VideoColorSpace, the chunks and
// AudioData, how they and VideoFrames are cloned and posted, and what the
// modules after this one (codecs.js, image_decoder.js) share.
(function () {
    'use strict';

    const g = globalThis;
    const M = g.__bro_media;
    const state = new WeakMap();

    const domError = (name, message) => new g.DOMException(message, name);
    const report = (e) => { if (typeof g.reportError === 'function') g.reportError(e); else console.error(e); };
    const missing = (v) => v === undefined || v === null;

    // An event of the engine's own, or a plain one of that type. dispatchEvent()
    // takes the trust from what it is given, so the first listener gives it back.
    function fire(target, event) {
        try {
            if (typeof event === 'string') event = new Event(event);
            const trust = (e) => { if (e === event) M.trust(e); };
            target.addEventListener(event.type, trust, true);
            try {
                target.dispatchEvent(event);
            } finally {
                target.removeEventListener(event.type, trust, true);
            }
        } catch (e) {
            report(e);
        }
    }

    function own(object) {
        const s = state.get(object);
        if (!s) throw new TypeError('Illegal invocation');
        return s;
    }

    function dictionary(v, what) {
        if (missing(v) || typeof v !== 'object') throw new TypeError(what + ': needs an object');
        return v;
    }

    function finite(v, what) {
        const n = Number(v);
        if (!Number.isFinite(n)) throw new TypeError(what + ' is not a number');
        return n;
    }
    const whole = (v, what) => Math.trunc(finite(v, what));

    const isShared = (v) => typeof g.SharedArrayBuffer === 'function' && v instanceof g.SharedArrayBuffer;

    // The bytes themselves, not a copy.
    function bytesOf(source, what) {
        const view = ArrayBuffer.isView(source);
        const buffer = view ? source.buffer : source;
        if (!(buffer instanceof ArrayBuffer) && !isShared(buffer)) {
            throw new TypeError(what + ': needs an ArrayBuffer or a view of one');
        }
        if (buffer.detached) throw new TypeError(what + ': the buffer is detached');
        return view ? new Uint8Array(buffer, source.byteOffset, source.byteLength) : new Uint8Array(buffer);
    }

    // An init's `transfer`, checked; its buffers go once the object is made.
    function transferList(init, what) {
        if (missing(init.transfer)) return [];
        const list = Array.from(init.transfer);
        list.forEach((buffer, i) => {
            if (!(buffer instanceof ArrayBuffer)) throw domError('DataCloneError', what + ': only an ArrayBuffer is transferred');
            if (buffer.detached) throw domError('DataCloneError', what + ': a buffer to transfer is detached');
            if (list.indexOf(buffer) !== i) throw domError('DataCloneError', what + ': a buffer is transferred twice');
        });
        return list;
    }
    function detach(list) {
        for (const buffer of list) buffer.transfer(0);
    }

    function tag(C, name) {
        Object.defineProperty(C, 'name', { value: name, configurable: true });
        Object.defineProperty(C.prototype, Symbol.toStringTag, { value: name, configurable: true });
        return C;
    }

    // ---- VideoColorSpace ---------------------------------------------------

    const SPACES = {
        primaries: ['bt709', 'bt470bg', 'smpte170m', 'bt2020', 'smpte432'],
        transfer: ['bt709', 'smpte170m', 'iec61966-2-1', 'linear', 'pq', 'hlg'],
        matrix: ['rgb', 'bt709', 'bt470bg', 'smpte170m', 'bt2020-ncl'],
    };

    class VideoColorSpace {
        constructor(init) {
            const o = missing(init) ? {} : dictionary(init, 'VideoColorSpace');
            const said = (key) => {
                if (missing(o[key])) return null;
                const v = String(o[key]);
                if (!SPACES[key].includes(v)) throw new TypeError("VideoColorSpace: '" + v + "' is not one of its " + key);
                return v;
            };
            state.set(this, {
                primaries: said('primaries'), transfer: said('transfer'), matrix: said('matrix'),
                fullRange: missing(o.fullRange) ? null : !!o.fullRange,
            });
        }
        get primaries() { return own(this).primaries; }
        get transfer() { return own(this).transfer; }
        get matrix() { return own(this).matrix; }
        get fullRange() { return own(this).fullRange; }
        toJSON() { return Object.assign({}, own(this)); }
    }
    tag(VideoColorSpace, 'VideoColorSpace');

    // ---- the chunks --------------------------------------------------------

    function chunkClass(name) {
        return tag(class {
            constructor(init) {
                dictionary(init, name);
                if (init.type !== 'key' && init.type !== 'delta') throw new TypeError(name + ": `type` is 'key' or 'delta'");
                const timestamp = whole(init.timestamp, name + ': timestamp');
                const duration = missing(init.duration) ? null : whole(init.duration, name + ': duration');
                if (duration < 0) throw new TypeError(name + ': duration is less than 0');
                const given = transferList(init, name);
                state.set(this, { type: init.type, timestamp, duration, bytes: bytesOf(init.data, name).slice() });
                detach(given);
            }
            get type() { return own(this).type; }
            get timestamp() { return own(this).timestamp; }
            get duration() { return own(this).duration; }
            get byteLength() { return own(this).bytes.length; }
            copyTo(destination) {
                const from = own(this).bytes;
                const to = bytesOf(destination, name + '.copyTo');
                if (to.length < from.length) throw new TypeError(name + '.copyTo: needs ' + from.length + ' bytes');
                to.set(from);
            }
        }, name);
    }
    const EncodedVideoChunk = chunkClass('EncodedVideoChunk');
    const EncodedAudioChunk = chunkClass('EncodedAudioChunk');

    // ---- AudioData ---------------------------------------------------------

    // Samples by the name of how they are written, less its '-planar': to -1..1
    // and back, a whole one from a whole one by the bits it has.
    const whole8 = (v) => Math.max(0, Math.min(255, v));
    const whole16 = (v) => Math.max(-32768, Math.min(32767, v));
    const whole32 = (v) => Math.max(-2147483648, Math.min(2147483647, v));
    const SAMPLES = {
        u8: { bytes: 1, view: Uint8Array, to: (v) => (v - 128) / 128, from: (f, r) => whole8(r(f * 128) + 128) },
        s16: { bytes: 2, view: Int16Array, to: (v) => v / 32768, from: (f, r) => whole16(r(f * 32768)) },
        s32: { bytes: 4, view: Int32Array, to: (v) => v / 2147483648, from: (f, r) => whole32(r(f * 2147483648)) },
        f32: { bytes: 4, view: Float32Array, to: (v) => v, from: (f) => f },
    };

    function sampleFormat(name, what) {
        const s = String(name);
        const planar = s.endsWith('-planar');
        const base = planar ? s.slice(0, -7) : s;
        if (!Object.hasOwn(SAMPLES, base)) throw new TypeError(what + ": there is no format '" + s + "'");
        return { kind: SAMPLES[base], planar };
    }

    // The samples are kept as they came: `data`, a view of its own.
    class AudioData {
        constructor(init) {
            dictionary(init, 'AudioData');
            const { kind } = sampleFormat(init.format, 'AudioData');
            const rate = finite(init.sampleRate, 'AudioData: sampleRate');
            const frames = whole(init.numberOfFrames, 'AudioData: numberOfFrames');
            const channels = whole(init.numberOfChannels, 'AudioData: numberOfChannels');
            if (rate <= 0 || frames <= 0 || channels <= 0) throw new TypeError('AudioData: a rate, a length and channels are needed');
            const timestamp = whole(init.timestamp, 'AudioData: timestamp');
            const from = bytesOf(init.data, 'AudioData');
            const need = frames * channels * kind.bytes;
            if (from.length < need) throw new TypeError('AudioData: ' + from.length + ' bytes, where its samples are ' + need);
            const given = transferList(init, 'AudioData');
            state.set(this, {
                format: String(init.format), rate, frames, channels, timestamp,
                data: new kind.view(from.slice(0, need).buffer),
            });
            detach(given);
        }
        get format() { return own(this).format; }
        get sampleRate() { return own(this).rate; }
        get numberOfFrames() { return own(this).frames; }
        get numberOfChannels() { return own(this).channels; }
        get duration() {
            const s = own(this);
            return s.rate ? Math.trunc(s.frames * 1e6 / s.rate) : 0;
        }
        get timestamp() { return own(this).timestamp; }

        allocationSize(options) { return copyPlan(own(this), options).bytes; }

        copyTo(destination, options) {
            const s = own(this);
            const p = copyPlan(s, options);
            const to = bytesOf(destination, 'AudioData.copyTo');
            if (to.length < p.bytes) throw new RangeError('AudioData.copyTo: needs ' + p.bytes + ' bytes');
            const from = sampleFormat(s.format, 'AudioData');
            const channels = p.planar ? 1 : s.channels;
            const out = new p.kind.view(p.count * channels);
            const convert = from.kind !== p.kind;
            const round = from.kind === SAMPLES.f32 ? Math.round : Math.floor;
            for (let c = 0; c < channels; c++) {
                const channel = p.planar ? p.plane : c;
                const step = from.planar ? 1 : s.channels;
                let at = from.planar ? channel * s.frames + p.offset : p.offset * s.channels + channel;
                for (let i = c; i < out.length; i += channels, at += step) {
                    out[i] = convert ? p.kind.from(from.kind.to(s.data[at]), round) : s.data[at];
                }
            }
            to.set(new Uint8Array(out.buffer));
        }

        clone() {
            const s = own(this);
            if (!s.data) throw domError('InvalidStateError', 'AudioData: it is closed');
            return made(AudioData, Object.assign({}, s));
        }

        close() {
            Object.assign(own(this), { format: null, rate: 0, frames: 0, channels: 0, data: null });
        }
    }
    tag(AudioData, 'AudioData');

    // One of a class's, of a state that is known to be right.
    function made(C, s) {
        const object = Object.create(C.prototype);
        state.set(object, s);
        return object;
    }

    function copyPlan(s, options) {
        if (!s.data) throw domError('InvalidStateError', 'AudioData: it is closed');
        dictionary(options, 'AudioData');
        const { kind, planar } = sampleFormat(missing(options.format) ? s.format : options.format, 'AudioData');
        const plane = whole(options.planeIndex, 'AudioData: planeIndex');
        const offset = missing(options.frameOffset) ? 0 : whole(options.frameOffset, 'AudioData: frameOffset');
        if (plane < 0 || plane >= (planar ? s.channels : 1)) throw new RangeError('AudioData: there is no plane ' + plane);
        if (offset < 0 || offset >= s.frames) throw new RangeError('AudioData: frameOffset is past the end');
        const count = missing(options.frameCount) ? s.frames - offset : whole(options.frameCount, 'AudioData: frameCount');
        if (count < 0 || count > s.frames - offset) throw new RangeError('AudioData: frameCount is past the end');
        return { kind, planar, plane, offset, count, bytes: count * (planar ? 1 : s.channels) * kind.bytes };
    }

    // Interleaved floats, which is what the sessions take.
    function interleaved(s) {
        if (s.format === 'f32') return s.data;
        const { kind, planar } = sampleFormat(s.format, 'AudioData');
        const out = new Float32Array(s.frames * s.channels);
        for (let c = 0; c < s.channels; c++) {
            for (let i = 0; i < s.frames; i++) {
                out[i * s.channels + c] = kind.to(s.data[planar ? c * s.frames + i : i * s.channels + c]);
            }
        }
        return out;
    }

    // ---- posted, and cloned ------------------------------------------------

    // (js/media_source.js adds MediaSourceHandle.)
    const CLASSES = { EncodedVideoChunk, EncodedAudioChunk, AudioData };

    // For a Worker's messages (host_worker_msg.cpp): a plain object that says it
    // all, and the object of one again.
    M.packMedia = (object) => {
        const s = own(object);
        if (object instanceof AudioData && !s.data) throw domError('DataCloneError', 'AudioData: it is closed');
        return Object.assign({ of: object[Symbol.toStringTag] }, s);
    };
    const unpackMedia = (packed) => {
        const { of, ...s } = packed;
        if (Object.hasOwn(CLASSES, of)) return made(CLASSES[of], s);
        // One of js/rtc_transform.js, which is there once its name is touched.
        if (!g[of] || M.unpackMedia === unpackMedia) throw domError('DataCloneError', 'there is no ' + of + ' here');
        return M.unpackMedia(packed);
    };
    M.unpackMedia = unpackMedia;
    M.closeMedia = (object) => { if (object instanceof AudioData) object.close(); };

    // structuredClone and a MessageChannel's ends in one realm
    // (`__brokitPlatformObjects`): a clone waits here between being written and read.
    const waiting = new Map();
    let ticket = 0;
    const cloneOf = (v) => {
        if (v instanceof AudioData ? v.format === null : v instanceof g.VideoFrame && v.format === null) {
            throw domError('DataCloneError', v[Symbol.toStringTag] + ': it is closed');
        }
        // (A chunk never changes: its clone has the same bytes.)
        return typeof v.clone === 'function' ? v.clone() : made(v.constructor, own(v));
    };
    const kinds = [['AudioData', AudioData], ['EncodedVideoChunk', EncodedVideoChunk],
        ['EncodedAudioChunk', EncodedAudioChunk], ['VideoFrame', g.VideoFrame]];

    if (g.__brokitPlatformObjects) {
        for (const [name, C] of kinds) {
            g.__brokitPlatformObjects.register({
                name,
                prototype: C.prototype,
                is: (v) => v instanceof C,
                write(v) {
                    const copy = cloneOf(v);
                    waiting.set(++ticket, copy);
                    if (waiting.size > 64) {   // some that nobody came for
                        const [first, left] = waiting.entries().next().value;
                        waiting.delete(first);
                        if (left.close) left.close();
                    }
                    return String(ticket);
                },
                read(text) {
                    const copy = waiting.get(Number(text));
                    waiting.delete(Number(text));
                    if (!copy) throw domError('DataCloneError', 'a ' + name + ' is not stored');
                    return copy;
                },
            });
        }
    }

    // And their transfer, by the same way the streams have theirs.
    const streams = g.__brokit_web && g.__brokit_web.streams;
    if (streams && typeof streams.transferOf === 'function') {
        const before = streams.transferOf;
        streams.transferOf = (v) => {
            if (!(v instanceof AudioData) && !(v instanceof g.VideoFrame)) return before(v);
            return { clone: cloneOf(v), commit() { v.close(); } };
        };
    }

    M.shared = {
        state, own, domError, report, fire, missing, dictionary, finite, whole, bytesOf, transferList, detach, tag, interleaved, made,
        classes: CLASSES,
    };
    Object.assign(g, { VideoColorSpace, EncodedVideoChunk, EncodedAudioChunk, AudioData });
})();
