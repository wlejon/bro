// ImageDecoder (docs/webcodecs-api.js) over an `images` session of
// `__bro_media` (host_media_hooks.cpp). Runs after codecs.js.
//
// Decodes are answered in the order asked, one at the session at a time. A GIF
// that comes by a stream is looked into as it comes, by a session of what there
// is so far; the other formats once they are whole.
(function () {
    'use strict';

    const g = globalThis;
    const M = g.__bro_media;
    const { state, own, domError, missing, dictionary, whole, bytesOf, transferList, detach, tag, watch, unwatch } = M.shared;

    const IMAGE_TYPES = ['image/png', 'image/apng', 'image/jpeg', 'image/gif', 'image/webp', 'image/avif', 'image/bmp', 'image/jxl'];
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
        set selected(v) {
            const t = own(this);
            if (t.of.closed || t.selected === !!v) return;
            t.selected = !!v;
            abortDecodes(t.of, domError('AbortError', 'ImageDecoder: another track was selected'));
        }
    }
    tag(ImageTrack, 'ImageTrack');

    class ImageTrackList {
        constructor() { illegal(); }
        get ready() { return own(this).ready; }
        get length() { return own(this).tracks.length; }
        get selectedIndex() { return own(this).tracks.findIndex((t) => t.selected); }
        get selectedTrack() { return own(this).tracks.find((t) => t.selected) || null; }
        [Symbol.iterator]() { return own(this).tracks[Symbol.iterator](); }
    }
    tag(ImageTrackList, 'ImageTrackList');

    function deferred() {
        const d = {};
        d.promise = new Promise((resolve, reject) => { d.resolve = resolve; d.reject = reject; });
        d.promise.catch(() => {});   // whoever asks for it hears; nobody has to
        return d;
    }

    const encodingError = (why) => domError('EncodingError', 'ImageDecoder: ' + why);

    function joined(parts, length) {
        const all = new Uint8Array(length);
        let at = 0;
        for (const part of parts) {
            all.set(part, at);
            at += part.length;
        }
        return all;
    }

    const isGif = (b) => b.length > 13 && b[0] === 0x47 && b[1] === 0x49 && b[2] === 0x46;
    // A file cut short that still says what it is has a track, if no frame.
    const looksRight = (b) => isGif(b) || (b.length >= 24 && ((b[0] === 0x89 && b[1] === 0x50 && b[2] === 0x4e && b[3] === 0x47) ||
        (b[0] === 0xff && b[1] === 0xd8 && b[2] === 0xff) || (b[0] === 0x52 && b[1] === 0x49 && b[8] === 0x57 && b[9] === 0x45)));

    // A session of `bytes`, in place of the one before.
    function open(s, bytes) {
        if (s.session) s.session.close();
        s.bytes = bytes;
        s.session = M.images(bytes);
        s.opened = false;
        s.outstanding = 1;
        s.asked = null;
        watch(s.pump);
    }

    // As much as there is of a stream, once that is of use to somebody.
    function look(s) {
        if (s.closed || s.complete || !s.parts || s.outstanding > 0 || s.seen === s.length) return;
        const first = s.decodes[0], track = own(s.tracks).tracks[0];
        if (track && !(first && first.waits)) return;
        const bytes = joined(s.parts, s.length);
        s.parts = [bytes];
        s.seen = s.length;
        if (isGif(bytes)) open(s, bytes);
    }

    function setTrack(s, frames, plays) {
        const about = {
            animated: frames > 1, frameCount: frames, repetitionCount: frames > 1 ? (plays ? plays - 1 : Infinity) : 0,
        };
        const list = own(s.tracks);
        if (list.tracks.length) {
            Object.assign(own(list.tracks[0]), about);
            return;
        }
        const track = make(ImageTrack, Object.assign({ of: s, selected: true }, about));
        list.tracks.push(track);
        Object.defineProperty(s.tracks, 0, { value: track, enumerable: true, configurable: true });
        s.ready.resolve(undefined);
    }

    function finished(s) {
        if (!s.complete || s.closed) return;
        s.completed.resolve(undefined);
        s.bytes = s.parts = null;
    }

    // Everything is there, or was from the start.
    function whole_(s, bytes) {
        s.complete = true;
        open(s, bytes);
    }

    // The decode that is first goes to the session, or is answered.
    function next(s) {
        while (!s.closed && s.decodes.length && !s.asked && s.opened) {
            const d = s.decodes[0];
            const track = s.tracks.selectedTrack;
            let why = null;
            if (!track) why = domError('InvalidStateError', 'ImageDecoder: no track is selected');
            else if (s.broken) why = s.broken;
            else if (d.index < 0) why = new RangeError('ImageDecoder: there is no frame ' + d.index);
            else if (d.index >= track.frameCount) {
                if (!s.complete) {
                    d.waits = true;
                    look(s);
                    return;
                }
                why = new RangeError('ImageDecoder: there is no frame ' + d.index);
            }
            if (why) {
                s.decodes.shift();
                d.reject(why);
                continue;
            }
            d.waits = false;
            s.asked = d;
            s.session.frame(d.index, d.token);
            s.outstanding++;
            watch(s.pump);
        }
    }

    function pump(s) {
        const got = s.session ? s.session.poll() : null;
        if (!got) return false;
        for (const out of got) {
            if (out.kind === 'taken') {
                s.outstanding--;
            } else if (out.kind === 'chunk') {
                s.opened = true;
                setTrack(s, out.timestamp, out.duration);
                if (s.decodes.length) s.decodes[0].waits = false;   // there may be enough for it now
                finished(s);
            } else if (out.kind === 'picture') {
                const d = s.asked && s.asked.token === out.token ? s.asked : null;
                s.asked = null;
                if (!d || s.decodes[0] !== d) { out.frame.close(); continue; }   // aborted
                s.decodes.shift();
                d.resolve({ image: out.frame, complete: true });
            } else if (out.kind === 'error') {
                const why = encodingError(out.message);
                if (!s.opened) {
                    s.outstanding = 0;   // (nothing after it is run)
                    if (!s.complete) break;   // there may be enough of it later
                    if (!looksRight(s.bytes)) {
                        end(s, why);
                        return false;
                    }
                    s.broken = why;
                    s.opened = true;
                    if (!own(s.tracks).tracks.length) setTrack(s, 1, 1);
                    finished(s);
                    break;
                }
                const d = s.asked;
                s.asked = null;
                if (d && s.decodes[0] === d) {
                    if (s.complete) s.broken = why;
                    else d.waits = true;   // its end is not here yet
                }
            }
        }
        const first = s.decodes[0];
        if (!(first && first.waits && !s.complete)) next(s);
        look(s);
        return s.outstanding > 0;
    }

    function abortDecodes(s, why) {
        for (const d of s.decodes.splice(0)) d.reject(why);
    }

    // Closed, or broken: what is asked for from now on is refused with `after`.
    function end(s, why, after) {
        if (s.closed) return;
        s.closed = after || why;
        unwatch(s.pump);
        if (s.session) s.session.close();
        s.session = s.bytes = s.parts = null;
        if (s.reader) s.reader.cancel(why).catch(() => {});
        s.ready.reject(why);
        s.completed.reject(why);
        abortDecodes(s, why);
    }

    async function gather(s, stream) {
        s.reader = stream.getReader();
        for (;;) {
            const { done, value } = await s.reader.read();
            if (s.closed) return;
            if (done) break;
            const part = bytesOf(value, 'ImageDecoder').slice();
            s.parts.push(part);
            s.length += part.length;
            look(s);
        }
        s.reader = null;
        whole_(s, joined(s.parts, s.length));
        for (const d of s.decodes) d.waits = false;
    }

    class ImageDecoder {
        constructor(init) {
            dictionary(init, 'ImageDecoder');
            const type = String(init.type).toLowerCase();
            if (missing(init.type) || !/^[\w.+-]+\/[\w.+-]+$/.test(type)) {
                throw new TypeError("ImageDecoder: '" + init.type + "' is not a MIME type");
            }
            if (missing(init.data)) throw new TypeError('ImageDecoder: `data` is required');
            const stream = typeof init.data.getReader === 'function';
            const given = transferList(init, 'ImageDecoder');
            let bytes = null;
            if (stream) {
                if (init.data.locked) throw new TypeError('ImageDecoder: the stream is locked');
            } else {
                bytes = bytesOf(init.data, 'ImageDecoder').slice();
                if (!bytes.length) throw new TypeError('ImageDecoder: `data` is empty');
            }
            const ready = deferred();
            const s = {
                type, complete: false, closed: null, broken: null, session: null, opened: false, outstanding: 0, tokens: 0,
                decodes: [], asked: null, bytes: null, parts: stream ? [] : null, length: 0, seen: 0, reader: null,
                ready, completed: deferred(), tracks: make(ImageTrackList, { ready: ready.promise, tracks: [] }),
            };
            s.pump = () => pump(s);
            state.set(this, s);
            detach(given);

            if (!IMAGE_TYPES.includes(type)) end(s, domError('NotSupportedError', 'ImageDecoder: ' + type + ' is not decoded'));
            else if (stream) gather(s, init.data).catch((e) => end(s, encodingError(e && e.message)));
            else whole_(s, bytes);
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
            d.index = index;
            d.token = ++s.tokens;
            d.waits = false;
            s.decodes.push(d);
            if (s.decodes.length === 1) next(s);
            return d.promise;
        }

        reset() {
            const s = own(this);
            if (s.closed) throw s.closed;
            abortDecodes(s, domError('AbortError', 'ImageDecoder: it was reset'));
        }

        close() {
            const s = own(this);
            end(s, domError('AbortError', 'ImageDecoder: it was closed'), domError('InvalidStateError', 'ImageDecoder: it is closed'));
            s.type = '';
            if (own(s.tracks).tracks.length) delete s.tracks[0];
            own(s.tracks).tracks = [];
        }

        static isTypeSupported(type) {
            return Promise.resolve(IMAGE_TYPES.includes(String(type).toLowerCase()));
        }
    }
    tag(ImageDecoder, 'ImageDecoder');

    Object.assign(g, { ImageDecoder, ImageTrack, ImageTrackList });
})();
