// navigator.mediaCapabilities and getVideoPlaybackQuality()
// (docs/media-capabilities-api.js).
//
// What the GPU decodes is what its driver says (video/decode_limits.cpp): the
// sizes, and the rate of the highest level. How fast the software decodes is
// measured on the videos played; before there were any, it is a guess by the
// number of cores.
(function () {
    'use strict';

    const g = globalThis;
    const M = g.__bro_media;
    const { missing, dictionary, finite, whole, tag, videoCodec } = M.shared;

    // Pixels a second for each core, up to so many of them.
    const DECODES = { vp8: [40e6, 4], vp9: [35e6, 8], av1: [30e6, 8] };
    const ENCODES = { vp8: [25e6, 4], vp9: [15e6, 8] };
    // What any machine decodes, however slow a busy moment made it look: 720p at 30.
    const ALWAYS = 1280 * 720 * 30;
    const SPARE = 0.8;           // of the speed there is, what a video may need
    const MOST_ACROSS = 16384;    // of a picture decoded in software
    // What says by itself which codec is in it.
    const PLAIN = /^audio\/(mpeg|mp3|flac|x-flac|wav|x-wav|wave|vnd\.wave|opus)$/;

    const guess = ([each, most]) => each * Math.min(most, (g.navigator && g.navigator.hardwareConcurrency) || 4);

    // ---- what is asked -----------------------------------------------------

    function oneOf(v, names, what) {
        const s = String(v);
        if (!names.includes(s)) throw new TypeError(what + " is not '" + s + "'");
        return s;
    }
    function required(c, key, what) {
        if (c[key] === undefined) throw new TypeError(what + ': `' + key + '` is required');
        return c[key];
    }

    // {base, codec} of a contentType: one codec, and nothing else said.
    function contentType(text, kind, what) {
        const bad = (why) => new TypeError(what + ".contentType: '" + text + "' " + why);
        const parts = text.split(';').map((s) => s.trim());
        const base = parts.shift().toLowerCase();
        if (!/^[\w!#$&^.+-]+\/[\w!#$&^.+-]+$/.test(base)) throw bad('is not a MIME type');
        if (!base.startsWith(kind + '/') && !base.startsWith('application/')) throw bad('is not of ' + kind);
        if (parts.length > 1) throw bad('has more than `codecs`');
        let codec = '';
        if (parts.length) {
            const m = /^codecs\s*=\s*(?:"([^"]*)"|([^\s"]+))$/i.exec(parts[0]);
            if (!m) throw bad('has more than `codecs`');
            codec = (m[1] === undefined ? m[2] : m[1]).trim();
            if (!codec || codec.includes(',')) throw bad('does not name one codec');
        } else if (!PLAIN.test(base)) {
            throw bad('does not say its codec');
        }
        return { base, codec };
    }

    function readVideo(given, webrtc) {
        const what = 'video', v = dictionary(given, what);
        const c = {
            contentType: String(required(v, 'contentType', what)),
            width: whole(required(v, 'width', what), 'video.width'),
            height: whole(required(v, 'height', what), 'video.height'),
            bitrate: whole(required(v, 'bitrate', what), 'video.bitrate'),
            framerate: finite(required(v, 'framerate', what), 'video.framerate'),
        };
        if (c.framerate <= 0) throw new TypeError('video.framerate is 0 or less');
        if (v.hasAlphaChannel !== undefined) c.hasAlphaChannel = !!v.hasAlphaChannel;
        if (v.hdrMetadataType !== undefined) {
            c.hdrMetadataType = oneOf(v.hdrMetadataType, ['smpteSt2086', 'smpteSt2094-10', 'smpteSt2094-40'], 'video.hdrMetadataType');
        }
        if (v.colorGamut !== undefined) c.colorGamut = oneOf(v.colorGamut, ['srgb', 'p3', 'rec2020'], 'video.colorGamut');
        if (v.transferFunction !== undefined) {
            c.transferFunction = oneOf(v.transferFunction, ['srgb', 'pq', 'hlg'], 'video.transferFunction');
        }
        if (v.scalabilityMode !== undefined) c.scalabilityMode = String(v.scalabilityMode);
        if (v.spatialScalability !== undefined) c.spatialScalability = !!v.spatialScalability;
        return [c, webrtc ? null : contentType(c.contentType, 'video', what)];
    }
    function readAudio(given, webrtc) {
        const what = 'audio', a = dictionary(given, what);
        const c = { contentType: String(required(a, 'contentType', what)) };
        if (a.channels !== undefined) c.channels = String(a.channels);
        if (a.bitrate !== undefined) c.bitrate = whole(a.bitrate, 'audio.bitrate');
        if (a.samplerate !== undefined) c.samplerate = whole(a.samplerate, 'audio.samplerate');
        if (a.spatialRendering !== undefined) c.spatialRendering = !!a.spatialRendering;
        return [c, webrtc ? null : contentType(c.contentType, 'audio', what)];
    }

    function read(configuration, types, what) {
        const c = dictionary(configuration, what);
        const type = oneOf(required(c, 'type', what), types, what + ': type');
        if (missing(c.video) && missing(c.audio)) throw new TypeError(what + ': needs `video` or `audio`');
        const said = { type };
        const [video, videoType] = missing(c.video) ? [] : readVideo(c.video, type === 'webrtc');
        const [audio, audioType] = missing(c.audio) ? [] : readAudio(c.audio, type === 'webrtc');
        if (video) said.video = video;
        if (audio) said.audio = audio;
        return { said, video, videoType, audio, audioType };
    }

    // ---- what there is -----------------------------------------------------

    const NONE = { supported: false, smooth: false, powerEfficient: false };
    const EASY = { supported: true, smooth: true, powerEfficient: true };

    function decoding(codec, v) {
        if (!codec || !M.decodes(codec.name)) return NONE;
        const { width: w, height: h } = v, need = w * h * v.framerate;
        const plain = codec.name === 'vp9' ? codec.profile % 2 === 0 : codec.profile === 0;
        // (A call's pictures are decoded in software.)
        const d = plain && !codec.call ? M.deviceLimits(codec.name, codec.depth) : null;
        if (d && w >= d.minWidth && h >= d.minHeight && (!d.maxWidth || (w <= d.maxWidth && h <= d.maxHeight))) {
            return { supported: true, smooth: !d.rate || need <= d.rate, powerEfficient: true };
        }
        const each = DECODES[codec.name];
        if (!each || w > MOST_ACROSS || h > MOST_ACROSS) return NONE;
        const speed = M.softwareSpeed(codec.name) || guess(each);
        return { supported: true, smooth: need <= Math.max(ALWAYS, SPARE * speed), powerEfficient: false };
    }

    function encoding(codec, v) {
        const each = codec && ENCODES[codec.name];
        if (!each || codec.profile || v.width > MOST_ACROSS - 1 || v.height > MOST_ACROSS - 1) return NONE;
        return { supported: true, smooth: v.width * v.height * v.framerate <= SPARE * guess(each), powerEfficient: false };
    }

    // The codec of a type as canPlayType() has it, where 'vp9' will do.
    const LOOSE = { 'vp8.0': 'vp8', vp9: 'vp09.00.10.08', 'vp9.0': 'vp09.00.10.08' };
    const codecOf = (type) => videoCodec(LOOSE[type.codec] || type.codec);

    // Whether calls have what 'video/VP9' and the like name, and which codec that is.
    function called(c, kind, side) {
        const C = side === 'send' ? g.RTCRtpSender : g.RTCRtpReceiver;
        const base = c.contentType.split(';')[0].trim().toLowerCase();
        const known = typeof C === 'function' ? C.getCapabilities(kind) : null;
        if (!known || !known.codecs.some((one) => one.mimeType.toLowerCase() === base)) return null;
        return { name: base.split('/')[1], profile: 0, depth: 8, call: true };
    }

    function worst(all) {
        const of = (key) => all.every((one) => one[key]);
        return { supported: of('supported'), smooth: of('smooth'), powerEfficient: of('powerEfficient') };
    }

    function answer(asked, takes, side) {
        const { said, video, videoType, audio, audioType } = asked, found = [];
        const cost = side === 'send' ? encoding : decoding;
        if (video) {
            const codec = videoType ? (takes(videoType, video) ? codecOf(videoType) : null) : called(video, 'video', side);
            // (What a dynamic range is mastered for is not read here.)
            found.push(video.hdrMetadataType || video.hasAlphaChannel ? NONE : cost(codec, video));
        }
        if (audio) {
            const has = audioType ? takes(audioType, audio) : called(audio, 'audio', side);
            found.push(has && !audio.spatialRendering ? EASY : NONE);
        }
        return Object.assign(worst(found), { configuration: said });
    }

    // ---- navigator.mediaCapabilities ---------------------------------------

    let making = false;
    class MediaCapabilities {
        constructor() {
            if (!making) throw new TypeError('Illegal constructor');
        }
        async decodingInfo(configuration) {
            const what = 'decodingInfo';
            if (this !== capabilities) throw new TypeError('Illegal invocation');
            const asked = read(configuration, ['file', 'media-source', 'webrtc'], what);
            const type = asked.said.type;
            const keys = configuration.keySystemConfiguration;
            if (!missing(keys)) {
                dictionary(keys, what + ': keySystemConfiguration');
                if (type === 'webrtc') throw new TypeError(what + ': a call has no keySystemConfiguration');
            }
            const takes = type === 'file'
                ? (t, c) => M.canPlay(c.contentType)
                : (t, c) => typeof g.MediaSource === 'function' && g.MediaSource.isTypeSupported(c.contentType);
            const info = answer(asked, takes, 'receive');
            // Nothing here is decrypted.
            if (!missing(keys)) Object.assign(info, NONE);
            info.keySystemAccess = null;
            return info;
        }
        async encodingInfo(configuration) {
            if (this !== capabilities) throw new TypeError('Illegal invocation');
            const asked = read(configuration, ['record', 'webrtc'], 'encodingInfo');
            const takes = (t, c) => typeof g.MediaRecorder === 'function' && g.MediaRecorder.isTypeSupported(c.contentType);
            const info = answer(asked, takes, 'send');
            const mode = asked.video && asked.video.scalabilityMode;
            if (mode && !(asked.said.type === 'webrtc' ? /^L1T[1-3]$/ : /^L1T1$/).test(mode)) Object.assign(info, NONE);
            return info;
        }
    }
    tag(MediaCapabilities, 'MediaCapabilities');
    making = true;
    const capabilities = new MediaCapabilities();
    making = false;
    if (g.navigator) {
        Object.defineProperty(g.navigator, 'mediaCapabilities', { get() { return capabilities; }, enumerable: true, configurable: true });
    }

    // ---- getVideoPlaybackQuality --------------------------------------------

    if (typeof g.HTMLVideoElement === 'function') {
        const states = new WeakMap();
        class VideoPlaybackQuality {
            constructor() {
                if (!making) throw new TypeError('Illegal constructor');
            }
        }
        const members = { creationTime: 0, totalVideoFrames: 1, droppedVideoFrames: 2, corruptedVideoFrames: 3 };
        for (const name of Object.keys(members)) {
            Object.defineProperty(VideoPlaybackQuality.prototype, name, {
                enumerable: true, configurable: true,
                get() {
                    const s = states.get(this);
                    if (!s) throw new TypeError('Illegal invocation');
                    return s[members[name]];
                },
            });
        }
        tag(VideoPlaybackQuality, 'VideoPlaybackQuality');
        g.VideoPlaybackQuality = VideoPlaybackQuality;
        Object.defineProperty(g.HTMLVideoElement.prototype, 'getVideoPlaybackQuality', {
            enumerable: true, configurable: true, writable: true,
            value: function getVideoPlaybackQuality() {
                if (!(this instanceof g.HTMLVideoElement)) throw new TypeError('Illegal invocation');
                const [shown, dropped] = M.pictureCounts(this);
                making = true;
                const quality = new VideoPlaybackQuality();
                making = false;
                states.set(quality, [g.performance.now(), shown + dropped, dropped, 0]);
                return quality;
            },
        });
    }

    g.MediaCapabilities = MediaCapabilities;
})();
