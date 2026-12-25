// WebCodecs (docs/webcodecs-api.js): the encoders and decoders, their chunks,
// AudioData, VideoColorSpace and ImageDecoder. VideoFrame is native
// (host_video_frame.cpp).
//
// Each codec is a session on a thread of its own (`__bro_media`,
// host_media_hooks.cpp). While one has work outstanding, a timer of this realm
// takes what it gave: so it is on a page, in a frame, and in a worker.
//
// `VideoEncoder` is also the name of bro's file writer (docs/video-api.js): a
// config with an `output` callback makes this one, through videoEncoderOf.
(function () {
    'use strict';

    const g = globalThis;
    const M = g.__bro_media;
    const state = new WeakMap();

    const domError = (name, message) => new g.DOMException(message, name);
    const report = (e) => { if (typeof g.reportError === 'function') g.reportError(e); else console.error(e); };
    const missing = (v) => v === undefined || v === null;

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

    function bytesOf(source, what) {
        if (ArrayBuffer.isView(source)) return new Uint8Array(source.buffer, source.byteOffset, source.byteLength);
        if (source instanceof ArrayBuffer) return new Uint8Array(source);
        if (typeof g.SharedArrayBuffer === 'function' && source instanceof g.SharedArrayBuffer) return new Uint8Array(source);
        throw new TypeError(what + ': needs an ArrayBuffer or a view of one');
    }

    function tag(C, name) {
        Object.defineProperty(C, 'name', { value: name, configurable: true });
        Object.defineProperty(C.prototype, Symbol.toStringTag, { value: name, configurable: true });
        return C;
    }

    // `on<type>` of a class whose objects are EventTargets.
    const handlers = new WeakMap();
    function handler(C, type) {
        Object.defineProperty(C.prototype, 'on' + type, {
            enumerable: true,
            configurable: true,
            get() {
                const h = handlers.get(this);
                return (h && h[type]) || null;
            },
            set(fn) {
                let h = handlers.get(this);
                if (!h) handlers.set(this, h = { asked: new Set() });
                h[type] = typeof fn === 'function' ? fn : null;
                if (h.asked.has(type)) return;
                h.asked.add(type);
                this.addEventListener(type, (event) => { if (h[type]) h[type].call(this, event); });
            },
        });
    }

    // ---- taking what the sessions gave ------------------------------------

    const active = new Set();   // functions that answer false once there is nothing more to come
    let timer = 0;

    function tick() {
        timer = 0;
        for (const pump of Array.from(active)) {
            if (!active.delete(pump)) continue;   // stopped by one before it
            // What it calls may ask for it again, whatever it answers.
            try { if (pump()) active.add(pump); } catch (e) { report(e); }
        }
        arm();
    }
    function arm() {
        if (!timer && active.size) timer = g.setTimeout(tick, 2);
    }
    function watch(pump) {
        active.add(pump);
        arm();
    }

    // ---- the state every codec has ----------------------------------------

    function makeCore(owner, init, name) {
        dictionary(init, name);
        if (typeof init.output !== 'function' || typeof init.error !== 'function') {
            throw new TypeError(name + ': needs an `output` and an `error` callback');
        }
        const core = {
            owner, name, output: init.output, error: init.error, state: 'unconfigured',
            queued: 0, runs: [], flushes: new Map(), tokens: 0, life: 0, needsKey: true, config: null,
        };
        core.pump = () => pump(core);
        state.set(owner, core);
        return core;
    }

    // Everything is dropped; a flush that waited is told why.
    function drop(core, why) {
        core.life++;
        const runs = core.runs;
        core.runs = [];
        active.delete(core.pump);
        for (const run of runs) run.session.close();
        const flushes = Array.from(core.flushes.values());
        core.flushes.clear();
        for (const f of flushes) f.reject(why);
        if (core.queued) {
            core.queued = 0;
            dequeued(core);
        }
    }

    function dequeued(core) {
        const life = core.life;
        Promise.resolve().then(() => { if (life === core.life) core.owner.dispatchEvent(new Event('dequeue')); });
    }

    function fail(core, why) {
        if (core.state === 'closed') return;
        core.state = 'closed';
        drop(core, why);
        try { core.error.call(undefined, why); } catch (e) { report(e); }
    }

    function pump(core) {
        const life = core.life;
        let taken = false;
        while (core.runs.length) {
            const run = core.runs[0];
            const got = run.session.poll();
            if (!got) return false;   // closed for the page: a reload
            for (const out of got) {
                if (out.kind === 'taken') {
                    run.outstanding--;
                    core.queued--;
                    taken = true;
                } else if (out.kind === 'flushed') {
                    run.outstanding--;
                    const f = core.flushes.get(out.token);
                    core.flushes.delete(out.token);
                    if (f) f.resolve(undefined);
                } else if (out.kind === 'error') {
                    fail(core, domError('EncodingError', core.name + ': ' + out.message));
                    return false;
                } else {
                    try { run.give(out); } catch (e) { report(e); }
                    if (life !== core.life) return core.runs.length > 0;   // reset() or close() in the callback
                }
            }
            if (run.outstanding > 0 || core.runs.length < 2) break;
            run.session.close();
            core.runs.shift();
        }
        if (taken) dequeued(core);
        return core.runs.some((run) => run.outstanding > 0);
    }

    // A configuration's session. What the one before still holds comes first.
    function begin(core, session, give) {
        const before = core.runs[core.runs.length - 1];
        if (before) {
            before.session.flush(0, false, 0);
            before.outstanding++;
        }
        core.runs.push({ session, give, outstanding: 0 });
        watch(core.pump);
    }

    function configure(core, config, supported, start) {
        if (core.state === 'closed') throw domError('InvalidStateError', core.name + ': it is closed');
        core.state = 'configured';
        core.needsKey = true;
        core.config = config;
        if (supported) return start();
        const life = core.life;
        Promise.resolve().then(() => {
            if (life === core.life) fail(core, domError('NotSupportedError', core.name + ': this configuration is not supported'));
        });
    }

    function send(core, post) {
        const run = core.runs[core.runs.length - 1];
        if (!run) return;   // its configuration is about to be refused
        post(run.session);
        run.outstanding++;
        core.queued++;
        watch(core.pump);
    }

    function configured(core) {
        if (core.state !== 'configured') throw domError('InvalidStateError', core.name + ': it is ' + core.state);
    }

    function flush(core) {
        if (core.state !== 'configured') {
            return Promise.reject(domError('InvalidStateError', core.name + ': it is ' + core.state));
        }
        core.needsKey = true;
        return new Promise((resolve, reject) => {
            const token = ++core.tokens;
            core.flushes.set(token, { resolve, reject });
            const run = core.runs[core.runs.length - 1];
            if (!run) return;
            run.session.flush(token, false, 0);
            run.outstanding++;
            watch(core.pump);
        });
    }

    function reset(core) {
        if (core.state === 'closed') throw domError('InvalidStateError', core.name + ': it is closed');
        core.state = 'unconfigured';
        drop(core, domError('AbortError', core.name + ': it was reset'));
    }

    function close(core) {
        if (core.state === 'closed') throw domError('InvalidStateError', core.name + ': it is closed');
        core.state = 'closed';
        drop(core, domError('AbortError', core.name + ': it was closed'));
    }

    // What the four codecs share, put on each one's own prototype.
    function codecMembers(C, queueName) {
        const members = {
            get state() { return own(this).state; },
            flush() {
                const core = state.get(this);
                return core ? flush(core) : Promise.reject(new TypeError('Illegal invocation'));
            },
            reset() { reset(own(this)); },
            close() { close(own(this)); },
        };
        Object.defineProperties(C.prototype, Object.getOwnPropertyDescriptors(members));
        Object.defineProperty(C.prototype, queueName, {
            get() { return own(this).queued; }, enumerable: true, configurable: true,
        });
        handler(C, 'dequeue');
    }

    // ---- what a codec string names ----------------------------------------

    function videoCodec(name) {
        const s = String(name);
        if (s === 'vp8' || s === 'vp08' || /^vp08\./.test(s)) return { name: 'vp8', profile: 0 };
        if (s === 'vp9') return { name: 'vp9', profile: 0 };
        const vp9 = /^vp09\.(\d\d)\.(\d\d)\.(\d\d)(\..*)?$/.exec(s);
        if (vp9) return { name: 'vp9', profile: Number(vp9[1]) };
        if (/^av01\.\d\.\d\d[MH]\.\d\d/.test(s)) return { name: 'av1', profile: Number(s.charAt(5)) };
        if (/^avc[13]\.[0-9a-f]{6}$/i.test(s)) return { name: 'h264', profile: 0 };
        if (/^(hvc1|hev1)\./.test(s)) return { name: 'h265', profile: 0 };
        return null;
    }

    function requireCodec(config, what) {
        if (typeof config.codec !== 'string' || !config.codec.trim()) throw new TypeError(what + ': `codec` is required');
    }

    function size(v, what) {
        const n = whole(v, what);
        if (n <= 0) throw new TypeError(what + ' is 0 or less');
        return n;
    }

    // `config`'s members this browser knows, checked by `members`.
    function read(config, members, what) {
        dictionary(config, what);
        requireCodec(config, what);
        const out = { codec: config.codec };
        for (const key of Object.keys(members)) {
            if (config[key] === undefined) continue;
            out[key] = members[key](config[key], what + ': ' + key);
        }
        return out;
    }
    const text = (v) => String(v);
    const flag = (v) => !!v;
    const either = (...of) => (v, what) => {
        const s = String(v);
        if (!of.includes(s)) throw new TypeError(what + " is not '" + s + "'");
        return s;
    };
    const description = (v, what) => bytesOf(v, what).slice();
    const colorSpace = (v) => new VideoColorSpace(v).toJSON();
    const acceleration = either('no-preference', 'prefer-hardware', 'prefer-software');

    // ---- the pieces --------------------------------------------------------

    class VideoColorSpace {
        constructor(init) {
            const o = missing(init) ? {} : dictionary(init, 'VideoColorSpace');
            const said = (v) => (missing(v) ? null : String(v));
            state.set(this, {
                primaries: said(o.primaries), transfer: said(o.transfer), matrix: said(o.matrix),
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

    function chunkClass(name) {
        return tag(class {
            constructor(init) {
                dictionary(init, name);
                if (init.type !== 'key' && init.type !== 'delta') throw new TypeError(name + ": `type` is 'key' or 'delta'");
                state.set(this, {
                    type: init.type,
                    timestamp: whole(init.timestamp, name + ': timestamp'),
                    duration: missing(init.duration) ? null : whole(init.duration, name + ': duration'),
                    bytes: bytesOf(init.data, name).slice(),
                });
            }
            get type() { return own(this).type; }
            get timestamp() { return own(this).timestamp; }
            get duration() { return own(this).duration; }
            get byteLength() { return own(this).bytes.length; }
            copyTo(destination) {
                const to = bytesOf(destination, name + '.copyTo');
                const from = own(this).bytes;
                if (to.length < from.length) throw new TypeError(name + '.copyTo: needs ' + from.length + ' bytes');
                to.set(from);
            }
        }, name);
    }
    const EncodedVideoChunk = chunkClass('EncodedVideoChunk');
    const EncodedAudioChunk = chunkClass('EncodedAudioChunk');

    function chunkFrom(C, out) {
        return new C({
            type: out.key ? 'key' : 'delta', timestamp: out.timestamp,
            duration: out.duration > 0 ? out.duration : undefined, data: out.bytes,
        });
    }

    // Samples by the name of how they are written, less its '-planar'.
    const SAMPLES = {
        u8: { bytes: 1, view: Uint8Array, to: (v) => (v - 128) / 128, from: (f) => Math.max(0, Math.min(255, Math.round(f * 128 + 128))) },
        s16: { bytes: 2, view: Int16Array, to: (v) => v / 32768, from: (f) => Math.max(-32768, Math.min(32767, Math.round(f * 32768))) },
        s32: { bytes: 4, view: Int32Array, to: (v) => v / 2147483648, from: (f) => Math.max(-2147483648, Math.min(2147483647, Math.round(f * 2147483648))) },
        f32: { bytes: 4, view: Float32Array, to: (v) => v, from: (f) => f },
    };

    function sampleFormat(name, what) {
        const s = String(name);
        const planar = s.endsWith('-planar');
        const kind = SAMPLES[planar ? s.slice(0, -7) : s];
        if (!kind) throw new TypeError(what + ": there is no format '" + s + "'");
        return { kind, planar };
    }

    // An AudioData's samples are kept as they came: `data`, a view of its own.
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
            state.set(this, {
                format: String(init.format), rate, frames, channels, timestamp,
                data: new kind.view(from.slice(0, need).buffer),
            });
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
            for (let c = 0; c < channels; c++) {
                const channel = p.planar ? p.plane : c;
                const step = from.planar ? 1 : s.channels;
                let at = from.planar ? channel * s.frames + p.offset : p.offset * s.channels + channel;
                for (let i = c; i < out.length; i += channels, at += step) {
                    out[i] = convert ? p.kind.from(from.kind.to(s.data[at])) : s.data[at];
                }
            }
            to.set(new Uint8Array(out.buffer));
        }

        clone() {
            const s = own(this);
            if (!s.data) throw domError('InvalidStateError', 'AudioData: it is closed');
            const copy = Object.create(AudioData.prototype);
            state.set(copy, Object.assign({}, s));
            return copy;
        }

        close() {
            Object.assign(own(this), { format: null, rate: 0, frames: 0, channels: 0, data: null });
        }
    }
    tag(AudioData, 'AudioData');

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

    // ---- video -------------------------------------------------------------

    const videoEncoderMembers = {
        width: size, height: size, displayWidth: size, displayHeight: size,
        bitrate: size, framerate: (v, what) => {
            const n = finite(v, what);
            if (n <= 0) throw new TypeError(what + ' is 0 or less');
            return n;
        },
        hardwareAcceleration: acceleration, alpha: either('discard', 'keep'), scalabilityMode: text,
        bitrateMode: either('constant', 'variable', 'quantizer'), latencyMode: either('quality', 'realtime'),
        contentHint: text,
    };

    function readVideoEncoder(config) {
        const c = read(config, videoEncoderMembers, 'VideoEncoder');
        if (!c.width || !c.height) throw new TypeError('VideoEncoder: `width` and `height` are required');
        if (!c.displayWidth !== !c.displayHeight) throw new TypeError('VideoEncoder: displayWidth and displayHeight go together');
        return c;
    }

    function encodesVideo(c) {
        const codec = videoCodec(c.codec);
        return !!codec && (codec.name === 'vp8' || codec.name === 'vp9') && codec.profile === 0 &&
            c.width <= 16383 && c.height <= 16383 && c.alpha !== 'keep' && c.bitrateMode !== 'quantizer' &&
            (!c.scalabilityMode || c.scalabilityMode === 'L1T1');
    }

    class WebCodecsVideoEncoder extends EventTarget {
        constructor(init) {
            super();
            makeCore(this, init, 'VideoEncoder');
        }

        configure(config) {
            const core = own(this);
            const c = readVideoEncoder(config);
            configure(core, c, encodesVideo(c), () => {
                const session = M.videoEncoder({
                    vp8: videoCodec(c.codec).name === 'vp8', width: c.width, height: c.height,
                    fps: Math.max(1, Math.round(c.framerate || 30)), bitrate: c.bitrate || 0,
                    constant: c.bitrateMode === 'constant', realtime: c.latencyMode === 'realtime',
                });
                let described = false;
                begin(core, session, (out) => {
                    const metadata = {};
                    if (!described) {
                        described = true;
                        metadata.decoderConfig = {
                            codec: c.codec, codedWidth: c.width, codedHeight: c.height,
                            displayAspectWidth: c.displayWidth || c.width, displayAspectHeight: c.displayHeight || c.height,
                            colorSpace: { primaries: 'bt709', transfer: 'bt709', matrix: 'bt709', fullRange: false },
                        };
                    }
                    core.output.call(undefined, chunkFrom(EncodedVideoChunk, out), metadata);
                });
            });
        }

        encode(frame, options) {
            const core = own(this);
            if (!(frame instanceof g.VideoFrame) || frame.format === null) {
                throw new TypeError('VideoEncoder.encode: needs a VideoFrame that is not closed');
            }
            configured(core);
            send(core, (session) => session.picture(frame, frame.timestamp, frame.duration || 0, !!(options && options.keyFrame)));
        }

        static isConfigSupported(config) {
            return new Promise((resolve) => {
                const c = readVideoEncoder(config);
                resolve({ supported: encodesVideo(c), config: c });
            });
        }
    }
    codecMembers(WebCodecsVideoEncoder, 'encodeQueueSize');

    // The global's own class is the file writer's; both kinds are instances of it.
    const Writer = g.VideoEncoder;
    if (typeof Writer === 'function') {
        Object.setPrototypeOf(Writer.prototype, EventTarget.prototype);
        Object.setPrototypeOf(WebCodecsVideoEncoder.prototype, Writer.prototype);
        Object.defineProperty(WebCodecsVideoEncoder.prototype, 'constructor', { value: Writer, writable: true, configurable: true });
        Object.defineProperty(Writer, 'isConfigSupported', {
            value: WebCodecsVideoEncoder.isConfigSupported, writable: true, configurable: true,
        });
    }
    Object.defineProperty(WebCodecsVideoEncoder.prototype, Symbol.toStringTag, { value: 'VideoEncoder', configurable: true });
    M.videoEncoderOf = (init) => (typeof init.output === 'function' ? new WebCodecsVideoEncoder(init) : undefined);

    const videoDecoderMembers = {
        description, codedWidth: size, codedHeight: size, displayAspectWidth: size, displayAspectHeight: size,
        colorSpace, hardwareAcceleration: acceleration, optimizeForLatency: flag,
    };

    function decodesVideo(c) {
        const codec = videoCodec(c.codec);
        if (!codec || !M.decodes(codec.name)) return false;
        return (codec.name !== 'h264' && codec.name !== 'h265') || !!c.description;
    }

    class VideoDecoder extends EventTarget {
        constructor(init) {
            super();
            makeCore(this, init, 'VideoDecoder');
        }

        configure(config) {
            const core = own(this);
            const c = read(config, videoDecoderMembers, 'VideoDecoder');
            configure(core, c, decodesVideo(c), () => {
                const session = M.videoDecoder(videoCodec(c.codec).name, c.codedWidth || 0, c.codedHeight || 0, c.description, c.colorSpace);
                begin(core, session, (out) => core.output.call(undefined, out.frame));
            });
        }

        decode(chunk) { decode(own(this), chunk, EncodedVideoChunk); }

        static isConfigSupported(config) {
            return new Promise((resolve) => {
                const c = read(config, videoDecoderMembers, 'VideoDecoder');
                resolve({ supported: decodesVideo(c), config: c });
            });
        }
    }
    codecMembers(VideoDecoder, 'decodeQueueSize');
    tag(VideoDecoder, 'VideoDecoder');

    function decode(core, chunk, C) {
        if (!(chunk instanceof C)) throw new TypeError(core.name + '.decode: needs an ' + C.name);
        configured(core);
        const s = own(chunk);
        if (core.needsKey && s.type !== 'key') {
            throw domError('DataError', core.name + '.decode: a key chunk comes first after configure() and flush()');
        }
        core.needsKey = false;
        send(core, (session) => session.chunk(s.bytes, s.timestamp, s.duration || 0, s.type === 'key'));
    }

    // ---- audio -------------------------------------------------------------

    const audioEncoderMembers = {
        sampleRate: size, numberOfChannels: size, bitrate: size, bitrateMode: either('constant', 'variable'),
        opus: (v, what) => Object.assign({}, dictionary(v, what)),
    };

    function readAudio(config, members, name) {
        const c = read(config, members, name);
        if (!c.sampleRate || !c.numberOfChannels) throw new TypeError(name + ': `sampleRate` and `numberOfChannels` are required');
        return c;
    }

    function encodesAudio(c) {
        const packet = c.opus && c.opus.frameDuration;
        return c.codec === 'opus' && c.numberOfChannels <= 2 && c.sampleRate >= 3000 && c.sampleRate <= 384000 &&
            (missing(packet) || Number(packet) === 20000) &&
            (!c.opus || missing(c.opus.format) || c.opus.format === 'opus') &&
            (!c.bitrate || (c.bitrate >= 6000 && c.bitrate <= 510000));
    }

    class AudioEncoder extends EventTarget {
        constructor(init) {
            super();
            makeCore(this, init, 'AudioEncoder');
        }

        configure(config) {
            const core = own(this);
            const c = readAudio(config, audioEncoderMembers, 'AudioEncoder');
            configure(core, c, encodesAudio(c), () => {
                begin(core, M.audioEncoder(c.sampleRate, c.numberOfChannels, c.bitrate || 0), (out) => {
                    const metadata = {};
                    if (out.description) {
                        metadata.decoderConfig = {
                            codec: 'opus', sampleRate: c.sampleRate, numberOfChannels: c.numberOfChannels,
                            description: out.description,
                        };
                    }
                    core.output.call(undefined, chunkFrom(EncodedAudioChunk, out), metadata);
                });
            });
        }

        encode(data) {
            const core = own(this);
            const s = data instanceof AudioData ? own(data) : null;
            if (!s || !s.data) throw new TypeError('AudioEncoder.encode: needs an AudioData that is not closed');
            configured(core);
            if (!core.runs.length) return;
            if (s.rate !== core.config.sampleRate || s.channels !== core.config.numberOfChannels) {
                const life = core.life;
                Promise.resolve().then(() => {
                    if (life === core.life) {
                        fail(core, domError('EncodingError', 'AudioEncoder: ' + s.channels + ' channels at ' + s.rate +
                            ' Hz are not what it was configured for'));
                    }
                });
                return;
            }
            send(core, (session) => session.sound(interleaved(s), s.timestamp, s.rate, s.channels));
        }

        static isConfigSupported(config) {
            return new Promise((resolve) => {
                const c = readAudio(config, audioEncoderMembers, 'AudioEncoder');
                resolve({ supported: encodesAudio(c), config: c });
            });
        }
    }
    codecMembers(AudioEncoder, 'encodeQueueSize');
    tag(AudioEncoder, 'AudioEncoder');

    const audioDecoderMembers = { sampleRate: size, numberOfChannels: size, description };

    function decodesAudio(c) {
        if (c.codec === 'opus') return c.numberOfChannels <= 2 || !!c.description;
        return c.codec.startsWith('mp4a.') && !!c.description && M.decodes(c.codec);
    }

    class AudioDecoder extends EventTarget {
        constructor(init) {
            super();
            makeCore(this, init, 'AudioDecoder');
        }

        configure(config) {
            const core = own(this);
            const c = readAudio(config, audioDecoderMembers, 'AudioDecoder');
            configure(core, c, decodesAudio(c), () => {
                begin(core, M.audioDecoder(c.codec, c.sampleRate, c.numberOfChannels, c.description), (out) => {
                    core.output.call(undefined, new AudioData({
                        format: 'f32', sampleRate: out.rate, numberOfChannels: out.channels,
                        numberOfFrames: out.samples.length / out.channels, timestamp: out.timestamp, data: out.samples,
                    }));
                });
            });
        }

        decode(chunk) { decode(own(this), chunk, EncodedAudioChunk); }

        static isConfigSupported(config) {
            return new Promise((resolve) => {
                const c = readAudio(config, audioDecoderMembers, 'AudioDecoder');
                resolve({ supported: decodesAudio(c), config: c });
            });
        }
    }
    codecMembers(AudioDecoder, 'decodeQueueSize');
    tag(AudioDecoder, 'AudioDecoder');

    // ---- still images and animations ---------------------------------------

    const IMAGE_TYPES = ['image/png', 'image/apng', 'image/jpeg', 'image/gif', 'image/webp', 'image/avif', 'image/bmp'];
    let making = false;

    function make(C, s) {
        making = true;
        try {
            const object = new C();
            state.set(object, s);
            return object;
        } finally {
            making = false;
        }
    }
    const illegal = () => { if (!making) throw new TypeError('Illegal constructor'); };

    class ImageTrack {
        constructor() { illegal(); }
        get animated() { return own(this).animated; }
        get frameCount() { return own(this).frameCount; }
        get repetitionCount() { return own(this).repetitionCount; }
        get selected() { return own(this).selected; }
        set selected(v) { own(this).selected = !!v; }
    }
    tag(ImageTrack, 'ImageTrack');

    class ImageTrackList {
        constructor() { illegal(); }
        get ready() { return own(this).ready; }
        get length() { return own(this).tracks.length; }
        get selectedIndex() { return own(this).tracks.findIndex((t) => t.selected); }
        get selectedTrack() { return own(this).tracks.find((t) => t.selected) || null; }
    }
    tag(ImageTrackList, 'ImageTrackList');

    function deferred() {
        const d = {};
        d.promise = new Promise((resolve, reject) => { d.resolve = resolve; d.reject = reject; });
        d.promise.catch(() => {});   // whoever asks for it hears; nobody has to
        return d;
    }

    async function gather(stream) {
        const reader = stream.getReader();
        const parts = [];
        let length = 0;
        for (;;) {
            const { done, value } = await reader.read();
            if (done) break;
            const part = bytesOf(value, 'ImageDecoder').slice();
            parts.push(part);
            length += part.length;
        }
        const all = new Uint8Array(length);
        let at = 0;
        for (const part of parts) {
            all.set(part, at);
            at += part.length;
        }
        return all;
    }

    function imagePump(s) {
        const got = s.session ? s.session.poll() : null;
        if (!got) return false;
        for (const out of got) {
            if (out.kind === 'taken') {
                s.outstanding--;
            } else if (out.kind === 'chunk') {
                const frames = out.timestamp;
                const track = make(ImageTrack, {
                    animated: frames > 1, frameCount: frames, selected: true,
                    repetitionCount: frames > 1 ? (out.duration ? out.duration - 1 : Infinity) : 0,
                });
                const list = own(s.tracks);
                list.tracks.push(track);
                Object.defineProperty(s.tracks, 0, { value: track, enumerable: true, configurable: true });
                s.complete = true;
                s.ready.resolve(undefined);
                s.completed.resolve(undefined);
            } else if (out.kind === 'picture') {
                const d = s.decodes.get(out.token);
                s.decodes.delete(out.token);
                if (d) d.resolve({ image: out.frame, complete: true });
                else out.frame.close();
            } else if (out.kind === 'error') {
                const why = domError('EncodingError', 'ImageDecoder: ' + out.message);
                const d = s.decodes.get(out.token);
                if (d) {
                    s.decodes.delete(out.token);
                    d.reject(why);
                } else {
                    imageEnd(s, why);
                    return false;
                }
            }
        }
        return s.outstanding > 0;
    }

    // Closed, or broken: everything asked for is refused with `why`.
    function imageEnd(s, why) {
        s.closed = why;
        active.delete(s.pump);
        if (s.session) s.session.close();
        s.session = null;
        s.ready.reject(why);
        s.completed.reject(why);
        abortDecodes(s, why);
    }

    function abortDecodes(s, why) {
        const all = Array.from(s.decodes.values());
        s.decodes.clear();
        for (const d of all) d.reject(why);
    }

    class ImageDecoder {
        constructor(init) {
            dictionary(init, 'ImageDecoder');
            const type = String(init.type).toLowerCase();
            if (!/^image\/[\w.+-]+$/.test(type)) throw new TypeError("ImageDecoder: '" + init.type + "' is not an image type");
            if (missing(init.data)) throw new TypeError('ImageDecoder: `data` is required');
            const ready = deferred();
            const s = {
                type, complete: false, closed: null, session: null, outstanding: 0, tokens: 0, decodes: new Map(),
                ready, completed: deferred(), tracks: make(ImageTrackList, { ready: ready.promise, tracks: [] }),
            };
            s.pump = () => imagePump(s);
            state.set(this, s);

            const begin = (bytes) => {
                if (s.closed) return;
                s.session = M.images(bytes);
                s.outstanding = 1;
                watch(s.pump);
            };
            if (typeof init.data.getReader === 'function') {
                gather(init.data).then(begin).catch((e) => imageEnd(s, domError('EncodingError', 'ImageDecoder: ' + (e && e.message))));
            } else {
                const bytes = bytesOf(init.data, 'ImageDecoder');
                if (!bytes.length) throw new TypeError('ImageDecoder: `data` is empty');
                if (IMAGE_TYPES.includes(type)) begin(bytes);
            }
            if (!IMAGE_TYPES.includes(type)) {
                imageEnd(s, domError('NotSupportedError', 'ImageDecoder: ' + type + ' is not decoded'));
            }
        }

        get type() { return own(this).type; }
        get complete() { return own(this).complete; }
        get completed() { return own(this).completed.promise; }
        get tracks() { return own(this).tracks; }

        async decode(options) {
            const s = own(this);
            const index = options && !missing(options.frameIndex) ? whole(options.frameIndex, 'ImageDecoder: frameIndex') : 0;
            if (s.closed) throw s.closed;
            const d = deferred();
            const token = ++s.tokens;
            s.decodes.set(token, d);
            s.ready.promise.then(() => {
                if (!s.decodes.has(token)) return;
                const track = s.tracks.selectedTrack;
                let why = null;
                if (!track) why = domError('InvalidStateError', 'ImageDecoder: no track is selected');
                else if (index < 0 || index >= track.frameCount) why = new RangeError('ImageDecoder: there is no frame ' + index);
                if (why) {
                    s.decodes.delete(token);
                    d.reject(why);
                    return;
                }
                s.session.frame(index, token);
                s.outstanding++;
                watch(s.pump);
            }, () => {});
            return d.promise;
        }

        reset() {
            const s = own(this);
            if (s.closed) throw s.closed;
            abortDecodes(s, domError('AbortError', 'ImageDecoder: it was reset'));
        }

        close() {
            const s = own(this);
            if (!s.closed) imageEnd(s, domError('InvalidStateError', 'ImageDecoder: it is closed'));
        }

        static isTypeSupported(type) {
            return Promise.resolve(IMAGE_TYPES.includes(String(type).toLowerCase()));
        }
    }
    tag(ImageDecoder, 'ImageDecoder');

    // For the modules after this one, and for a reload.
    M.shared = { domError, report, missing, finite, tag, handler, watch };
    M.resetCodecs = () => {
        active.clear();
        timer = 0;
    };

    Object.assign(g, {
        VideoColorSpace, EncodedVideoChunk, EncodedAudioChunk, AudioData,
        VideoDecoder, AudioEncoder, AudioDecoder, ImageDecoder, ImageTrack, ImageTrackList,
    });
})();
