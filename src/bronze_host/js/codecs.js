// WebCodecs' encoders and decoders (docs/webcodecs-api.js). Their data is
// webcodecs_data.js, which runs before this; VideoFrame is native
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
    const {
        state, own, domError, report, missing, dictionary, finite, whole, bytesOf, tag, interleaved,
    } = M.shared;
    const { EncodedVideoChunk, EncodedAudioChunk, AudioData, VideoColorSpace } = g;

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
    const unwatch = (pump) => { active.delete(pump); };

    // ---- the state every codec has ----------------------------------------

    function makeCore(owner, init, name) {
        dictionary(init, name);
        if (typeof init.output !== 'function' || typeof init.error !== 'function') {
            throw new TypeError(name + ': needs an `output` and an `error` callback');
        }
        const core = {
            owner, name, output: init.output, error: init.error, state: 'unconfigured', queued: 0, telling: false,
            runs: [], flushes: new Map(), tokens: 0, life: 0, needsKey: true, config: null, turned: null,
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
        unwatch(core.pump);
        for (const run of runs) run.session.close();
        const flushes = Array.from(core.flushes.values());
        core.flushes.clear();
        if (core.queued) {
            core.queued = 0;
            dequeued(core);
        }
        for (const f of flushes) f.reject(why);
    }

    // One event for however many went at once, before a flush that waited for
    // them is answered.
    function dequeued(core) {
        if (core.telling) return;
        core.telling = true;
        Promise.resolve().then(() => {
            core.telling = false;
            core.owner.dispatchEvent(new Event('dequeue'));
        });
    }

    function fail(core, why) {
        if (core.state === 'closed') return;
        core.state = 'closed';
        drop(core, why);
        try { core.error.call(undefined, why); } catch (e) { report(e); }
    }

    function pump(core) {
        const life = core.life;
        while (core.runs.length) {
            const run = core.runs[0];
            const got = run.session.poll();
            if (!got) return false;   // closed for the page: a reload
            for (const out of got) {
                if (out.kind === 'taken') {
                    run.outstanding--;
                    core.queued--;
                    dequeued(core);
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
        core.turned = null;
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

    const VP9_LEVELS = ['10', '11', '20', '21', '30', '31', '40', '41', '50', '51', '52', '60', '61', '62'];
    const AVC_LEVELS = [9, 10, 11, 12, 13, 20, 21, 22, 30, 31, 32, 40, 41, 42, 50, 51, 52, 60, 61, 62];
    const AVC_PROFILES = ['42', '4d', '58', '64'];

    // { name, profile, depth } of a string that names one codec and no other;
    // null for the rest.
    function videoCodec(s) {
        if (s === 'vp8') return { name: 'vp8', profile: 0, depth: 8 };
        const vp9 = /^vp09\.0([0-3])\.(\d\d)\.(\d\d)(?:\.(\d\d)(?:\.\d\d){0,4})?$/.exec(s);
        if (vp9) {
            const profile = Number(vp9[1]), halved = vp9[4] === undefined ? profile % 2 === 0 : vp9[4] === '00' || vp9[4] === '01';
            const deep = vp9[3] === '10' || vp9[3] === '12';
            const right = VP9_LEVELS.includes(vp9[2]) && (deep || vp9[3] === '08') && deep === profile > 1 &&
                halved === (profile % 2 === 0) && (halved || vp9[4] === undefined || vp9[4] === '02' || vp9[4] === '03');
            return right ? { name: 'vp9', profile, depth: Number(vp9[3]) } : null;
        }
        const av1 = /^av01\.([0-2])\.(\d\d)[MH]\.(08|10|12)(?:\.|$)/.exec(s);
        if (av1) {
            const profile = Number(av1[1]), level = Number(av1[2]);
            return (level <= 23 || level === 31) && (av1[3] !== '12' || profile === 2) ?
                { name: 'av1', profile, depth: Number(av1[3]) } : null;
        }
        const avc = /^avc[13]\.([0-9a-f]{2})[0-9a-f]{2}([0-9a-f]{2})$/i.exec(s);
        if (avc) {
            const right = AVC_PROFILES.includes(avc[1].toLowerCase()) && AVC_LEVELS.includes(parseInt(avc[2], 16));
            return right ? { name: 'h264', profile: 0, depth: 8 } : null;
        }
        const hevc = /^(?:hvc1|hev1)\.([1-3])\.[0-9a-f]{1,8}\.[LH](\d{1,3})(?:\.[0-9a-f]{1,2}){0,6}$/i.exec(s);
        return hevc && Number(hevc[2]) % 3 === 0 && Number(hevc[2]) >= 30 && Number(hevc[2]) <= 186 ?
            { name: 'h265', profile: 0, depth: hevc[1] === '2' ? 10 : 8 } : null;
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
    const between = (least, most) => (v, what) => {
        const n = whole(v, what);
        if (n < least || n > most) throw new TypeError(what + ' is not from ' + least + ' to ' + most);
        return n;
    };
    const description = (v, what) => bytesOf(v, what).slice();
    const colorSpace = (v) => new VideoColorSpace(v).toJSON();
    const acceleration = either('no-preference', 'prefer-hardware', 'prefer-software');
    const quarterTurn = (v, what) => {
        const n = whole(v, what);
        if (![0, 90, 180, 270].includes(n)) throw new TypeError(what + ' is not 0, 90, 180 or 270');
        return n;
    };
    // How a codec's stream is laid out.
    const format = (...of) => (v, what) => {
        const f = dictionary(v, what).format;
        return { format: missing(f) ? of[0] : either(...of)(f, what + '.format') };
    };

    // (A duration of -1 is one that was not said.)
    function chunkFrom(C, out) {
        return new C({
            type: out.key ? 'key' : 'delta', timestamp: out.timestamp,
            duration: out.duration >= 0 ? out.duration : undefined, data: out.bytes,
        });
    }
    const length = (duration) => (missing(duration) ? -1 : duration);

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
        contentHint: text, avc: format('avc', 'annexb'), hevc: format('hevc', 'annexb'),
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
                const turned = core.turned = { said: false, rotation: 0, flip: false };
                let described = false;
                begin(core, session, (out) => {
                    const metadata = {};
                    if (!described) {
                        described = true;
                        metadata.decoderConfig = {
                            codec: c.codec, codedWidth: c.width, codedHeight: c.height,
                            displayAspectWidth: c.displayWidth || c.width, displayAspectHeight: c.displayHeight || c.height,
                            colorSpace: { primaries: 'bt709', transfer: 'bt709', matrix: 'bt709', fullRange: false },
                            rotation: turned.rotation, flip: turned.flip,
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
            // What the pictures are turned by is said once, for all of them.
            const turned = core.turned;
            if (turned && !turned.said) {
                Object.assign(turned, { said: true, rotation: frame.rotation, flip: frame.flip });
            } else if (turned && (turned.rotation !== frame.rotation || turned.flip !== frame.flip)) {
                throw domError('DataError', 'VideoEncoder.encode: the frame is turned another way than those before it');
            }
            send(core, (session) => session.picture(frame, frame.timestamp, length(frame.duration), !!(options && options.keyFrame)));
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
        colorSpace, hardwareAcceleration: acceleration, optimizeForLatency: flag, rotation: quarterTurn, flip: flag,
    };

    function readVideoDecoder(config) {
        const c = read(config, videoDecoderMembers, 'VideoDecoder');
        if (!c.codedWidth !== !c.codedHeight) throw new TypeError('VideoDecoder: codedWidth and codedHeight go together');
        if (!c.displayAspectWidth !== !c.displayAspectHeight) {
            throw new TypeError('VideoDecoder: displayAspectWidth and displayAspectHeight go together');
        }
        return c;
    }

    function decodesVideo(c) {
        const codec = videoCodec(c.codec);
        return !!codec && M.decodes(codec.name);
    }

    // The frame as the config has it looked at: its shape, and how it is turned.
    function shown(frame, c) {
        const w = frame.displayWidth, h = frame.displayHeight;
        let width = w, height = h;
        if (c.displayAspectWidth) {
            const aspect = c.displayAspectWidth / c.displayAspectHeight;
            if (aspect > w / h) width = Math.max(1, Math.round(h * aspect));
            else height = Math.max(1, Math.round(w / aspect));
        }
        if (width === w && height === h && !c.rotation && !c.flip) return frame;
        const aside = c.rotation === 90 || c.rotation === 270;
        const init = {
            rotation: c.rotation || 0, flip: !!c.flip,
            displayWidth: aside ? height : width, displayHeight: aside ? width : height,
        };
        const as = new g.VideoFrame(frame, init);
        frame.close();
        return as;
    }

    class VideoDecoder extends EventTarget {
        constructor(init) {
            super();
            makeCore(this, init, 'VideoDecoder');
        }

        configure(config) {
            const core = own(this);
            const c = readVideoDecoder(config);
            configure(core, c, decodesVideo(c), () => {
                const session = M.videoDecoder(videoCodec(c.codec).name, c.codedWidth || 0, c.codedHeight || 0, c.description, c.colorSpace);
                begin(core, session, (out) => core.output.call(undefined, shown(out.frame, c)));
            });
        }

        decode(chunk) { decode(own(this), chunk, EncodedVideoChunk); }

        static isConfigSupported(config) {
            return new Promise((resolve) => {
                const c = readVideoDecoder(config);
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
        send(core, (session) => session.chunk(s.bytes, s.timestamp, length(s.duration), s.type === 'key'));
    }

    // ---- audio -------------------------------------------------------------

    const opusMembers = {
        format: either('opus', 'ogg'), signal: either('auto', 'music', 'voice'),
        application: either('voip', 'audio', 'lowdelay'),
        frameDuration: (v, what) => {
            const n = between(2500, 120000)(v, what);
            if (n % 2500) throw new TypeError(what + ' is not a multiple of 2500');
            return n;
        },
        complexity: between(0, 10), packetlossperc: between(0, 100), useinbandfec: flag, usedtx: flag,
    };
    const opusUsual = {
        format: 'opus', signal: 'auto', application: 'audio', frameDuration: 20000,
        complexity: 9, packetlossperc: 0, useinbandfec: false, usedtx: false,
    };

    const audioEncoderMembers = {
        sampleRate: size, numberOfChannels: size, bitrate: size, bitrateMode: either('constant', 'variable'),
        opus: (v, what) => {
            const given = dictionary(v, what), out = {};
            for (const key of Object.keys(opusMembers)) {
                out[key] = given[key] === undefined ? opusUsual[key] : opusMembers[key](given[key], what + '.' + key);
            }
            return out;
        },
    };

    function readAudio(config, members, name) {
        const c = read(config, members, name);
        if (!c.sampleRate || !c.numberOfChannels) throw new TypeError(name + ': `sampleRate` and `numberOfChannels` are required');
        return c;
    }

    function readAudioEncoder(config) {
        const c = readAudio(config, audioEncoderMembers, 'AudioEncoder');
        if (c.codec === 'opus' && c.bitrate && (c.bitrate < 6000 || c.bitrate > 510000)) {
            throw new TypeError('AudioEncoder: Opus has from 6000 to 510000 bits a second');
        }
        return c;
    }

    const encodesAudio = (c) => c.codec === 'opus' && c.numberOfChannels <= 2 && c.sampleRate >= 3000 &&
        c.sampleRate <= 384000 && (!c.opus || c.opus.format === 'opus');

    class AudioEncoder extends EventTarget {
        constructor(init) {
            super();
            makeCore(this, init, 'AudioEncoder');
        }

        configure(config) {
            const core = own(this);
            const c = readAudioEncoder(config);
            configure(core, c, encodesAudio(c), () => {
                const how = Object.assign({ constant: c.bitrateMode === 'constant' }, c.opus);
                begin(core, M.audioEncoder(c.sampleRate, c.numberOfChannels, c.bitrate || 0, how), (out) => {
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
                const c = readAudioEncoder(config);
                resolve({ supported: encodesAudio(c), config: c });
            });
        }
    }
    codecMembers(AudioEncoder, 'encodeQueueSize');
    tag(AudioEncoder, 'AudioEncoder');

    const audioDecoderMembers = { sampleRate: size, numberOfChannels: size, description };
    const PLAIN = ['pcm-u8', 'pcm-s16', 'pcm-s24', 'pcm-s32', 'pcm-f32', 'ulaw', 'alaw'];
    const MP3 = ['mp3', 'mp4a.69', 'mp4a.6B'];
    const FLAC_HEAD = 42;   // bytes: "fLaC" and the block that says what the stream is

    function decodesAudio(c) {
        if (MP3.includes(c.codec)) return c.numberOfChannels <= 2;
        if (c.codec === 'flac') return c.numberOfChannels <= 8;
        if (c.codec === 'opus') return c.numberOfChannels <= 2;
        if (PLAIN.includes(c.codec)) return c.numberOfChannels <= 32 && c.sampleRate <= 768000;
        return c.codec.startsWith('mp4a.') && M.decodes(c.codec);
    }

    class AudioDecoder extends EventTarget {
        constructor(init) {
            super();
            makeCore(this, init, 'AudioDecoder');
        }

        configure(config) {
            const core = own(this);
            const c = readAudio(config, audioDecoderMembers, 'AudioDecoder');
            const described = c.codec !== 'flac' || (!!c.description && c.description.byteLength >= FLAC_HEAD);
            configure(core, c, decodesAudio(c) && described, () => {
                // AAC that is not described comes in frames that describe themselves.
                const name = MP3.includes(c.codec) ? 'mp3' : c.codec.startsWith('mp4a.') && !c.description ? 'adts' : c.codec;
                begin(core, M.audioDecoder(name, c.sampleRate, c.numberOfChannels, c.description), (out) => {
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

    // For the modules after this one, and for a reload.
    Object.assign(M.shared, { handler, watch, unwatch, videoCodec });
    M.resetCodecs = () => {
        active.clear();
        timer = 0;
    };

    Object.assign(g, { VideoDecoder, AudioEncoder, AudioDecoder });
})();
