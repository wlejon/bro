// MediaRecorder and BlobEvent (docs/media-recorder-api.js): a MediaStream's
// first picture track and first sound track into WebM, encoded on a thread of
// the recording's own (video/recorder_work.cpp).
(function () {
    'use strict';

    const g = globalThis;
    const M = g.__bro_media;
    const { domError, report, missing, tag, handler, watch } = M.shared;
    const { ownTrack, ownStream, streamClass, take, leave, now } = M.capture;
    const recorders = new WeakMap();

    function own(object) {
        const r = recorders.get(object);
        if (!r) throw new TypeError('Illegal invocation');
        return r;
    }

    class BlobEvent extends Event {
        constructor(type, init) {
            super(type, init);
            if (!init || !(init.data instanceof g.Blob)) throw new TypeError('BlobEvent: the `data` member is a Blob');
            Object.defineProperty(this, 'data', { value: init.data, enumerable: true });
            Object.defineProperty(this, 'timecode', {
                value: missing(init.timecode) ? 0 : Number(init.timecode), enumerable: true,
            });
        }
    }
    tag(BlobEvent, 'BlobEvent');

    // {video, vp8, audio} of a type that can be recorded, whose codecs may be
    // unsaid (undefined); null for the rest.
    function parseType(type) {
        const m = /^\s*(video|audio)\/webm\s*(?:;\s*codecs\s*=\s*(?:"([^"]*)"|([^";]*)))?\s*$/i.exec(type);
        if (!m) return null;
        const out = { container: m[1].toLowerCase(), video: undefined, audio: undefined };
        const said = m[2] !== undefined ? m[2] : m[3];
        if (said === undefined) return out;
        for (const part of said.split(',')) {
            const codec = part.trim().toLowerCase();
            if (codec === 'opus' && !out.audio) out.audio = 'opus';
            else if (out.container === 'video' && !out.video && (codec === 'vp8' || codec === 'vp8.0')) out.video = 'vp8';
            else if (out.container === 'video' && !out.video && (codec === 'vp9' || codec === 'vp9.0' || /^vp09\.00\./.test(codec))) out.video = 'vp9';
            else return null;
        }
        return out;
    }

    function bitsOf(options, key) {
        const v = options[key];
        if (missing(v)) return 0;
        const n = Number(v);
        return Number.isFinite(n) && n > 0 ? Math.min(Math.round(n), 2147483647) : 0;
    }

    // Events are tasks, in the order they came about.
    function later(r, event) {
        g.setTimeout(() => r.object.dispatchEvent(event), 0);
    }

    function flush(r, last) {
        r.session.flush(0, last, last ? r.length : 0);
        r.flushes++;
        watch(r.pump);
    }

    function pump(r) {
        const got = r.session ? r.session.poll() : null;
        if (!got) return false;
        for (const out of got) {
            if (out.kind === 'chunk') {
                give(r, out.bytes);
            } else if (out.kind === 'flushed') {
                r.flushes--;
                if (r.state === 'inactive' && !r.flushes) {
                    done(r);
                    return false;
                }
            } else if (out.kind === 'error') {
                const error = domError('EncodingError', 'MediaRecorder: ' + out.message);
                halt(r);
                fire(r, errorEvent(error));
                give(r, new Uint8Array(0));
                done(r);
                return false;
            }
        }
        return r.state !== 'inactive' || r.flushes > 0;   // while it records, an error may come
    }

    function fire(r, event) {
        try { r.object.dispatchEvent(event); } catch (e) { report(e); }
    }

    function errorEvent(error) {
        const event = new Event('error');
        Object.defineProperty(event, 'error', { value: error, enumerable: true });
        return event;
    }

    function give(r, bytes) {
        fire(r, new BlobEvent('dataavailable', {
            data: new g.Blob([bytes], { type: r.mimeType }), timecode: (g.performance.timeOrigin || 0) + r.began / 1000,
        }));
    }

    function done(r) {
        const session = r.session;
        r.session = null;
        if (session) session.close();
        fire(r, new Event('stop'));
    }

    // The recording's own time, in microseconds.
    const elapsed = (r, at) => at - r.began - r.paused;

    // Nothing more is taken from the tracks.
    function halt(r) {
        r.length = Math.max(0, elapsed(r, r.state === 'paused' ? r.pausedAt : now()));
        r.state = 'inactive';
        if (r.timer) g.clearTimeout(r.timer);
        r.timer = 0;
        for (const track of r.tracks) {
            leave(track, r.taker);
            ownTrack(track).watchers.delete(r.ended);
        }
        ownStream(r.stream).watchers.delete(r.changed);
    }

    function stop(r) {
        if (r.state === 'inactive') return;
        halt(r);
        flush(r, true);
    }

    // The encoder's thread is behind by as much as it may be: a picture is left out, sound never is.
    function taken(r, what) {
        if (r.state !== 'recording') return;
        const at = elapsed(r, what.timestamp);
        if (what.kind === 'video') {
            if (!r.session.busy()) r.session.picture(what.frame, Math.max(0, at), 0, false);
            return;
        }
        // What was heard before the start, or while it was paused, is cut off.
        const before = Math.max(0, -at, (r.resumedAt - what.timestamp));
        const skip = Math.ceil(before * what.rate / 1e6);
        const frames = what.samples.length / what.channels;
        if (skip >= frames) return;
        const samples = skip ? what.samples.slice(skip * what.channels) : what.samples;
        r.session.sound(samples, Math.max(0, at + skip * 1e6 / what.rate), what.rate, what.channels);
    }

    class MediaRecorder extends EventTarget {
        constructor(stream, options) {
            super();
            if (!(stream instanceof streamClass())) throw new TypeError('MediaRecorder: needs a MediaStream');
            const o = missing(options) ? {} : options;
            const asked = missing(o.mimeType) ? '' : String(o.mimeType);
            if (asked && !parseType(asked)) {
                throw domError('NotSupportedError', "MediaRecorder: '" + asked + "' is not recorded");
            }
            const all = bitsOf(o, 'bitsPerSecond');
            const r = {
                object: this, stream, asked, mimeType: asked, state: 'inactive', session: null, tracks: [], flushes: 0,
                videoBits: bitsOf(o, 'videoBitsPerSecond') || (all ? Math.max(1, all - Math.min(128000, Math.round(all / 5))) : 0),
                audioBits: bitsOf(o, 'audioBitsPerSecond') || (all ? Math.min(128000, Math.round(all / 5)) : 0),
                began: 0, paused: 0, pausedAt: 0, resumedAt: 0, length: 0, timer: 0,
            };
            r.pump = () => pump(r);
            r.taker = (what) => taken(r, what);
            r.ended = () => { if (!r.tracks.some((t) => ownTrack(t).live)) stop(r); };
            r.changed = () => {
                if (r.state === 'inactive') return;
                stop(r);
                later(r, errorEvent(domError('InvalidModificationError', "MediaRecorder: the stream's tracks changed")));
            };
            recorders.set(this, r);
        }

        get stream() { return own(this).stream; }
        get mimeType() { return own(this).mimeType; }
        get state() { return own(this).state; }
        get videoBitsPerSecond() { return own(this).videoBits; }
        get audioBitsPerSecond() { return own(this).audioBits; }
        get audioBitrateMode() { own(this); return 'variable'; }

        start(timeslice) {
            const r = own(this);
            if (r.state !== 'inactive' || r.session) throw domError('InvalidStateError', 'MediaRecorder.start: it is already recording');
            const slice = missing(timeslice) ? 0 : Math.max(1, Number(timeslice) || 0);
            const live = ownStream(r.stream).tracks.filter((t) => ownTrack(t).live);
            const type = parseType(r.asked) || { container: '' };
            const pictures = type.container === 'audio' ? undefined : live.find((t) => t.kind === 'video');
            const sound = live.find((t) => t.kind === 'audio');
            if (!pictures && !sound) throw domError('NotSupportedError', 'MediaRecorder.start: the stream has no track to record');

            const vp8 = type.video !== 'vp9';
            if (pictures && !r.videoBits) {
                const { width = 640, height = 480 } = pictures.getSettings();
                r.videoBits = Math.min(20000000, Math.max(300000, width * height * 3));
            }
            if (sound && !r.audioBits) r.audioBits = 128000;
            const codecs = [];
            if (pictures) codecs.push(vp8 ? 'vp8' : 'vp9');
            if (sound) codecs.push('opus');
            r.mimeType = (pictures ? 'video' : type.container || 'audio') + '/webm;codecs=' + codecs.join(',');

            r.session = M.recorder({
                video: !!pictures, vp8, videoBitrate: r.videoBits, audio: !!sound, audioBitrate: r.audioBits,
            });
            r.tracks = [pictures, sound].filter((t) => t);
            r.flushes = 0;
            r.paused = 0;
            r.state = 'recording';
            r.began = r.resumedAt = now();
            ownStream(r.stream).watchers.add(r.changed);
            later(r, new Event('start'));
            for (const track of r.tracks) {
                ownTrack(track).watchers.add(r.ended);
                take(track, r.taker);
            }
            watch(r.pump);
            if (!slice) return;
            const next = () => {
                if (r.state === 'recording') flush(r, false);
                r.timer = r.state === 'inactive' ? 0 : g.setTimeout(next, slice);
            };
            r.timer = g.setTimeout(next, slice);
        }

        stop() { stop(own(this)); }

        pause() {
            const r = own(this);
            if (r.state === 'inactive') throw domError('InvalidStateError', 'MediaRecorder.pause: it is not recording');
            if (r.state === 'paused') return;
            r.state = 'paused';
            r.pausedAt = now();
            later(r, new Event('pause'));
        }

        resume() {
            const r = own(this);
            if (r.state === 'inactive') throw domError('InvalidStateError', 'MediaRecorder.resume: it is not recording');
            if (r.state === 'recording') return;
            r.state = 'recording';
            r.resumedAt = now();
            r.paused += r.resumedAt - r.pausedAt;
            for (const track of r.tracks) if (track.kind === 'video') take(track, r.taker);   // what it shows by now
            later(r, new Event('resume'));
        }

        requestData() {
            const r = own(this);
            if (r.state === 'inactive') throw domError('InvalidStateError', 'MediaRecorder.requestData: it is not recording');
            flush(r, false);
        }

        static isTypeSupported(type) {
            const s = String(type);
            return s === '' || !!parseType(s);
        }
    }
    tag(MediaRecorder, 'MediaRecorder');
    for (const type of ['start', 'stop', 'dataavailable', 'pause', 'resume', 'error']) handler(MediaRecorder, type);

    Object.assign(g, { MediaRecorder, BlobEvent });
})();
