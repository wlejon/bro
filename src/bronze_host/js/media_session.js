// The Media Session API: `navigator.mediaSession` and `MediaMetadata`
// (docs/media-session-api.js). What the page says is kept here and handed to
// host_media_session.cpp through the native `__mediaSessionSet` it put on
// navigator; that file joins it with the media element that plays, tells the
// desktop, and calls `__bro_mediaAction` with each command that comes back.
//
// Compiled by bronze at build time (bro_compile_js in ../CMakeLists.txt) and
// entered from installMediaSession().
(function () {
    'use strict';

    const g = globalThis;
    const nav = g.navigator;
    const send = nav && nav.__mediaSessionSet;
    if (typeof send !== 'function') return;
    delete nav.__mediaSessionSet;

    // In the order of platform::desktop::MediaAction, whose bits they are;
    // PlayPause is made of the first two.
    const NATIVE = { play: 0, pause: 1, stop: 3, previoustrack: 4, nexttrack: 5, seekbackward: 6, seekforward: 7, seekto: 8 };
    const ACTIONS = [...Object.keys(NATIVE), 'skipad', 'togglemicrophone', 'togglecamera', 'togglescreenshare',
                     'hangup', 'previousslide', 'nextslide', 'enterpictureinpicture', 'voiceactivity'];

    const handlers = new Map();
    let metadata = null, playbackState = 'none', position = null;

    function largest(artwork) {
        let best = '', area = -1;
        for (const a of artwork) {
            let size = 0;
            for (const s of a.sizes.toLowerCase().split(/\s+/)) {
                const m = /^(\d+)x(\d+)$/.exec(s);
                if (m) size = Math.max(size, m[1] * m[2]);
                else if (s === 'any') size = Infinity;
            }
            if (size > area) { area = size; best = a.src; }
        }
        return best;
    }

    function tell() {
        let actions = 0;
        for (const name of handlers.keys()) if (name in NATIVE) actions |= 1 << NATIVE[name];
        const m = metadata;
        send(!!m, m ? m.title : '', m ? m.artist : '', m ? m.album : '', m ? largest(m.artwork) : '', playbackState,
             actions, !!position, position ? position.duration : 0, position ? position.playbackRate : 1,
             position ? position.position : 0);
    }

    function artworkOf(list) {
        if (list === undefined) return Object.freeze([]);
        if (list === null || typeof list !== 'object' || typeof list[Symbol.iterator] !== 'function')
            throw new TypeError('MediaMetadata: artwork is not a sequence');
        return Object.freeze(Array.from(list, function (image) {
            if (image === null || typeof image !== 'object' || image.src === undefined)
                throw new TypeError('MediaMetadata: an artwork image has no src');
            let src;
            try {
                src = new g.URL(String(image.src), g.document.baseURI).href;
            } catch (e) {
                throw new TypeError("MediaMetadata: '" + image.src + "' is not a valid URL");
            }
            return Object.freeze({
                src,
                sizes: image.sizes === undefined ? '' : String(image.sizes),
                type: image.type === undefined ? '' : String(image.type),
            });
        }));
    }

    class MediaMetadata {
        #title; #artist; #album; #artwork;
        constructor(init) {
            if (init !== undefined && init !== null && typeof init !== 'object' && typeof init !== 'function')
                throw new TypeError("Failed to construct 'MediaMetadata': the argument is not an object");
            const text = (v) => (v === undefined ? '' : String(v));
            const i = init || {};
            this.#title = text(i.title);
            this.#artist = text(i.artist);
            this.#album = text(i.album);
            this.#artwork = artworkOf(i.artwork);
        }
        get title() { return this.#title; }
        set title(v) { this.#title = String(v); if (metadata === this) tell(); }
        get artist() { return this.#artist; }
        set artist(v) { this.#artist = String(v); if (metadata === this) tell(); }
        get album() { return this.#album; }
        set album(v) { this.#album = String(v); if (metadata === this) tell(); }
        get artwork() { return this.#artwork; }
        set artwork(v) { this.#artwork = artworkOf(v); if (metadata === this) tell(); }
    }

    let making = false;
    class MediaSession {
        constructor() {
            if (!making) throw new TypeError('Illegal constructor');
        }
        get metadata() { return metadata; }
        set metadata(v) {
            if (v !== null && v !== undefined && !(v instanceof MediaMetadata))
                throw new TypeError("Failed to set 'metadata' on 'MediaSession': the value is not a MediaMetadata");
            metadata = v || null;
            tell();
        }
        get playbackState() { return playbackState; }
        set playbackState(v) {
            const s = String(v);
            if (s !== 'none' && s !== 'paused' && s !== 'playing') return;  // an enum attribute ignores the rest
            playbackState = s;
            tell();
        }
        setActionHandler(action, handler) {
            if (arguments.length < 2) throw new TypeError('setActionHandler: 2 arguments required');
            const name = String(action);
            if (!ACTIONS.includes(name))
                throw new TypeError("setActionHandler: '" + name + "' is not a valid MediaSessionAction");
            if (handler !== null && handler !== undefined && typeof handler !== 'function')
                throw new TypeError('setActionHandler: the handler is not a function');
            if (handler) handlers.set(name, handler);
            else handlers.delete(name);
            tell();
        }
        setPositionState(state) {
            const s = state || {};
            if (s.duration === undefined && s.position === undefined && s.playbackRate === undefined) {
                position = null;
                tell();
                return;
            }
            const fail = (why) => { throw new TypeError('setPositionState: ' + why); };
            if (s.duration === undefined) fail('duration is missing');
            const duration = Number(s.duration);
            const at = s.position === undefined ? 0 : Number(s.position);
            const playbackRate = s.playbackRate === undefined ? 1 : Number(s.playbackRate);
            if (!(duration >= 0)) fail('duration is negative or not a number');
            if (!(at >= 0 && at <= duration)) fail('position is not between 0 and duration');
            if (!Number.isFinite(playbackRate) || playbackRate === 0) fail('playbackRate is 0 or not finite');
            position = { duration, position: at, playbackRate };
            tell();
        }
    }

    for (const C of [MediaMetadata, MediaSession])
        Object.defineProperty(C.prototype, Symbol.toStringTag, { value: C.name, configurable: true });

    // A command: whether the page took it. `seconds` is where a seekto goes,
    // or how far a seekbackward / seekforward does when the desktop says.
    Object.defineProperty(g, '__bro_mediaAction', {
        configurable: true, writable: true, value: function (action, seconds) {
            const handler = handlers.get(action);
            if (!handler) return false;
            const details = { action };
            if (action === 'seekto') { details.seekTime = seconds; details.fastSeek = false; }
            else if (seconds > 0) details.seekOffset = seconds;
            try {
                handler(details);
            } catch (e) {
                g.reportError(e);
            }
            return true;
        },
    });

    making = true;
    const session = new MediaSession();
    making = false;
    Object.defineProperty(nav, 'mediaSession', { get() { return session; }, enumerable: true, configurable: true });
    g.MediaMetadata = MediaMetadata;
    g.MediaSession = MediaSession;
})();
