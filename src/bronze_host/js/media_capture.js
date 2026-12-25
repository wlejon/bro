// Media streams (docs/media-recorder-api.js): MediaStreamTrack, what a
// MediaStream has of its tracks, and captureStream() of a canvas and of a
// media element.
//
// Tracks come from sources: a canvas, an element's file, a microphone. A source
// is looked at once a frame, after the page has drawn (`__bro_media.onFrame`),
// and only while something takes from one of its tracks. What takes is a
// function given {kind, timestamp, frame} or {kind, timestamp, samples, rate,
// channels}, in the performance clock's microseconds; the frame is closed after.
//
// MediaStream itself is broaudio's, which createMediaStreamSource() needs it to
// be: extendMediaStream puts a constructor over it once the audio API is there.
(function () {
    'use strict';

    const g = globalThis;
    const M = g.__bro_media;
    const { domError, report, missing, tag, handler } = M.shared;

    const NOTHING_SEEN = -1;
    const now = () => g.performance.now() * 1000;
    const newId = () => g.crypto.randomUUID();

    // ---- sources -----------------------------------------------------------

    const running = new Set();   // the sources something takes from
    const polls = new Set();     // what else is called once a frame, with the time

    // A window with nothing new to show sleeps until a timer is due: sound that
    // is taken needs it awake.
    let alarm = 0;
    function tick() {
        const time = now();
        if (running.size && !alarm) alarm = g.setTimeout(() => { alarm = 0; }, 10);
        for (const source of Array.from(running)) look(source, time);
        for (const poll of Array.from(polls)) {
            try { poll(time); } catch (e) { report(e); }
        }
    }
    const schedule = () => M.onFrame(running.size || polls.size ? tick : null);
    function eachFrame(poll, wanted) {
        if (wanted === polls.has(poll)) return;
        if (wanted) polls.add(poll);
        else polls.delete(poll);
        schedule();
    }

    function look(source, time) {
        try {
            source.look(time);
        } catch (e) {
            report(e);
            source.end();
        }
    }

    class Source {
        constructor(kind) {
            this.kind = kind;
            this.tracks = new Set();   // the live ones, clones too
        }
        // What a new taker begins with is the source's to say.
        refresh() {}
        stopped() {}
        settings() { return {}; }

        update() {
            let taken = false;
            for (const t of this.tracks) if (t.takers.size) taken = true;
            if (taken === running.has(this)) return;
            if (taken) running.add(this);
            else {
                running.delete(this);
                this.stopped();
            }
            schedule();
        }

        // The source has no more: its tracks end, and are told.
        end() {
            for (const t of Array.from(this.tracks)) endTrack(t, true);
        }

        give(what) {
            for (const t of Array.from(this.tracks)) {
                if (!t.takers.size) continue;
                const given = t.enabled ? what : this.hidden(what);
                for (const take of Array.from(t.takers)) {
                    try { take(given); } catch (e) { report(e); }
                }
                if (given !== what && given.frame) given.frame.close();
            }
            if (what.frame) what.frame.close();
        }

        // What a disabled track gives: black, or silence.
        hidden(what) {
            if (!what.frame) return Object.assign({}, what, { samples: new Float32Array(what.samples.length) });
            const width = what.frame.displayWidth, height = what.frame.displayHeight;
            const frame = new g.VideoFrame(new Uint8Array(width * height * 4), {
                format: 'RGBX', codedWidth: width, codedHeight: height, timestamp: what.timestamp,
            });
            return Object.assign({}, what, { frame });
        }
    }

    class PictureSource extends Source {
        constructor() {
            super('video');
            this.seen = NOTHING_SEEN;
        }
        refresh() { this.seen = NOTHING_SEEN; }
        grab(hook, from, time) {
            const got = hook(from, this.seen, time);
            if (!got) return;
            this.seen = got[1];
            this.give({ kind: 'video', timestamp: time, frame: got[0] });
        }
    }

    // `rate`: undefined, whenever it was drawn on; 0, when it is asked for; else so many a second.
    class CanvasSource extends PictureSource {
        constructor(canvas, rate) {
            super();
            this.canvas = canvas;
            this.rate = rate;
            this.due = 0;
            this.requested = true;   // a stream begins with what the canvas shows
        }
        refresh() {
            super.refresh();
            this.requested = true;
        }
        look(time) {
            if (!this.requested) {
                // A frame that comes 2 ms early is not one too many.
                if (this.rate === 0 || time < this.due - 2000) return;
            } else {
                this.seen = NOTHING_SEEN;
            }
            const every = 1e6 / (this.rate || 60);
            this.due = Math.max(this.due + every, time + every / 2);
            this.requested = false;
            this.grab(M.canvasFrame, this.canvas, time);
        }
        settings() {
            const s = { width: this.canvas.width, height: this.canvas.height };
            if (this.rate) s.frameRate = this.rate;
            return s;
        }
    }

    class ElementPictures extends PictureSource {
        constructor(element) {
            super();
            this.element = element;
        }
        look(time) { this.grab(M.mediaFrame, this.element, time); }
        settings() { return { width: this.element.videoWidth, height: this.element.videoHeight }; }
    }

    // The sound of what the element played since the last look, read from its
    // file on a thread: the element's volume and `muted` are not in it.
    class ElementSound extends Source {
        constructor(element) {
            super('audio');
            this.element = element;
            this.session = null;
            this.at = null;
        }
        look(time) {
            const e = this.element;
            if (!this.session && !(this.session = M.mediaSound(e))) return this.end();
            const at = e.paused ? null : e.currentTime;
            // More than a second on, or back, is a seek.
            if (at !== null && this.at !== null && at > this.at && at - this.at < 1) {
                const length = (at - this.at) * 1e6, speed = e.playbackRate || 1;
                this.session.stretch(this.at * 1e6, length, time - length / speed, speed);
            }
            this.at = at;
            for (const out of this.session.poll() || []) {
                if (out.kind === 'error') throw new Error('captureStream: ' + out.message);
                if (out.kind !== 'sound') continue;
                this.give({
                    kind: 'audio', timestamp: out.timestamp, samples: out.samples, rate: out.rate, channels: out.channels,
                });
            }
        }
        stopped() {
            if (this.session) this.session.close();
            this.session = null;
            this.at = null;
        }
        settings() { return { sampleRate: 48000, channelCount: 2 }; }
    }

    class Microphone extends Source {
        constructor() {
            super('audio');
            this.id = 0;
        }
        look(time) {
            if (!this.id && !(this.id = M.openMicrophone())) return this.end();
            const samples = M.readMicrophone(this.id);
            if (!samples) return this.end();   // the host took it back
            if (!samples.length) return;
            this.give({ kind: 'audio', timestamp: time - samples.length / 48000 * 1e6, samples, rate: 48000, channels: 1 });
        }
        stopped() {
            if (this.id) M.closeMicrophone(this.id);
            this.id = 0;
        }
        settings() { return { sampleRate: 48000, channelCount: 1 }; }
    }

    // What a Web Audio graph gives its MediaStreamAudioDestinationNode.
    class GraphSound extends Source {
        constructor(node) {
            super('audio');
            this.node = node;
            this.begun = false;
        }
        look(time) {
            const samples = this.node._take();
            if (!samples) return this.end();   // its context is closed
            // What was recorded while nothing took is not for who takes now.
            const fresh = this.begun;
            this.begun = true;
            if (!fresh || !samples.length) return;
            const rate = this.node.context.sampleRate;
            this.give({ kind: 'audio', timestamp: time - samples.length / 2 / rate * 1e6, samples, rate, channels: 2 });
        }
        stopped() { this.begun = false; }
        settings() { return { sampleRate: this.node.context.sampleRate, channelCount: 2 }; }
    }

    // ---- tracks ------------------------------------------------------------

    const tracks = new WeakMap();   // MediaStreamTrack -> its state
    let making = null;

    function ownTrack(object) {
        const t = tracks.get(object);
        if (!t) throw new TypeError('Illegal invocation');
        return t;
    }

    class MediaStreamTrack extends EventTarget {
        constructor() {
            if (!making) throw new TypeError('Illegal constructor');
            super();
            tracks.set(this, making);
            making.object = this;
        }
        get kind() { return ownTrack(this).source.kind; }
        get id() { return ownTrack(this).id; }
        get label() { return ownTrack(this).label; }
        get enabled() { return ownTrack(this).enabled; }
        set enabled(v) {
            const t = ownTrack(this);
            if (t.enabled === !!v) return;
            t.enabled = !!v;
            t.source.refresh();
        }
        get muted() { return ownTrack(this).muted; }
        get readyState() { return ownTrack(this).live ? 'live' : 'ended'; }
        get contentHint() { return ownTrack(this).hint; }
        set contentHint(v) {
            const t = ownTrack(this);
            const s = String(v);
            const known = t.source.kind === 'video' ? ['', 'motion', 'detail', 'text'] : ['', 'speech', 'speech-recognition', 'music'];
            if (known.includes(s)) t.hint = s;
        }
        clone() {
            const t = ownTrack(this);
            const copy = makeTrack(this.constructor, t.source, t.label);
            const c = tracks.get(copy);
            c.enabled = t.enabled;
            c.hint = t.hint;
            c.muted = t.muted;
            if (!t.live) endTrack(c, false);
            return copy;
        }
        stop() { endTrack(ownTrack(this), false); }
        getSettings() { return Object.assign({ deviceId: '' }, ownTrack(this).source.settings()); }
        getCapabilities() {
            const { source } = ownTrack(this);
            return source.capabilities ? source.capabilities() : this.getSettings();
        }
        getConstraints() { return Object.assign({}, ownTrack(this).constraints); }
        applyConstraints(constraints) {
            const t = ownTrack(this);
            // What most sources give is what they have; a microphone's processing can be switched.
            try {
                if (t.live && t.source.constrain) t.source.constrain(constraints);
            } catch (e) {
                return Promise.reject(e);
            }
            t.constraints = missing(constraints) ? {} : Object.assign({}, constraints);
            return Promise.resolve();
        }
    }
    tag(MediaStreamTrack, 'MediaStreamTrack');
    for (const type of ['mute', 'unmute', 'ended']) handler(MediaStreamTrack, type);

    class CanvasCaptureMediaStreamTrack extends MediaStreamTrack {
        get canvas() { return ownTrack(this).source.canvas; }
        requestFrame() { ownTrack(this).source.requested = true; }
    }
    tag(CanvasCaptureMediaStreamTrack, 'CanvasCaptureMediaStreamTrack');

    function makeTrack(C, source, label) {
        const t = {
            object: null, source, label, id: newId(), live: true, enabled: true, muted: false, hint: '', constraints: {},
            takers: new Set(), watchers: new Set(),
        };
        making = t;
        try {
            new C();
        } finally {
            making = null;
        }
        source.tracks.add(t);
        return t.object;
    }

    function endTrack(t, tell) {
        if (!t.live) return;
        t.live = false;
        t.source.tracks.delete(t);
        t.source.update();
        if (tell) {
            const object = t.object;
            Promise.resolve().then(() => object.dispatchEvent(new Event('ended')));
        }
        for (const watcher of Array.from(t.watchers)) watcher();
        t.takers.clear();
    }

    // Whether a source has nothing to give for now: its tracks are told.
    function mute(source, muted) {
        for (const t of Array.from(source.tracks)) {
            if (t.muted === muted) continue;
            t.muted = muted;
            t.object.dispatchEvent(new Event(muted ? 'mute' : 'unmute'));
        }
    }

    // `taker` has what `track` gives, beginning with what there is now.
    function take(track, taker) {
        const t = ownTrack(track);
        if (!t.live) return;
        t.takers.add(taker);
        t.source.refresh();
        t.source.update();
        look(t.source, now());
    }
    function leave(track, taker) {
        const t = ownTrack(track);
        t.takers.delete(taker);
        t.source.update();
    }

    class MediaStreamTrackEvent extends Event {
        constructor(type, init) {
            super(type, init);
            if (!init || !(init.track instanceof MediaStreamTrack)) {
                throw new TypeError('MediaStreamTrackEvent: the `track` member is required');
            }
            Object.defineProperty(this, 'track', { value: init.track, enumerable: true });
        }
    }
    tag(MediaStreamTrackEvent, 'MediaStreamTrackEvent');

    // ---- streams -----------------------------------------------------------

    const streams = new WeakMap();   // MediaStream -> its state
    let Stream = null;

    function streamState(id, list) {
        return { id, tracks: list, listeners: new Map(), handlers: {}, watchers: new Set() };
    }

    function ownStream(object) {
        let s = streams.get(object);
        if (s) return s;
        if (!Stream || !(object instanceof Stream) || object === Stream.prototype) throw new TypeError('Illegal invocation');
        // createMediaStreamDestination's, or getUserMedia's: the microphone.
        s = streamState(newId(), [object._node
            ? makeTrack(MediaStreamTrack, new GraphSound(object._node), 'MediaStreamAudioDestinationNode')
            : makeTrack(MediaStreamTrack, new Microphone(), 'Microphone')]);
        streams.set(object, s);
        return s;
    }

    function streamClass() {
        // Reading the name brings in the audio API, which has it extended.
        if (!Stream && typeof g.MediaStream !== 'function') throw domError('NotSupportedError', 'there is no MediaStream here');
        return Stream;
    }

    function dispatch(stream, event) {
        const s = ownStream(stream);
        Object.defineProperty(event, 'target', { value: stream, configurable: true });
        Object.defineProperty(event, 'currentTarget', { value: stream, configurable: true });
        const call = (fn, self) => { try { fn.call(self, event); } catch (e) { report(e); } };
        const h = s.handlers[event.type];
        if (h) call(h, stream);
        const listeners = s.listeners.get(event.type);
        for (const [listener, once] of listeners ? Array.from(listeners) : []) {
            if (once) listeners.delete(listener);
            if (typeof listener === 'function') call(listener, stream);
            else if (typeof listener.handleEvent === 'function') call(listener.handleEvent, listener);
        }
        return !event.defaultPrevented;
    }

    // Tracks put in, or taken out, by us: the page is told.
    function change(stream, track, added) {
        const s = ownStream(stream);
        if (added === s.tracks.includes(track)) return;
        s.tracks = added ? s.tracks.concat(track) : s.tracks.filter((t) => t !== track);
        dispatch(stream, new MediaStreamTrackEvent(added ? 'addtrack' : 'removetrack', { track }));
    }

    function needTrack(v, what) {
        if (!(v instanceof MediaStreamTrack)) throw new TypeError(what + ': needs a MediaStreamTrack');
        return v;
    }

    const streamMembers = {
        get id() { return ownStream(this).id; },
        get active() { return ownStream(this).tracks.some((t) => tracks.get(t).live); },
        getTracks() { return ownStream(this).tracks.slice(); },
        getAudioTracks() { return ownStream(this).tracks.filter((t) => t.kind === 'audio'); },
        getVideoTracks() { return ownStream(this).tracks.filter((t) => t.kind === 'video'); },
        getTrackById(id) { return ownStream(this).tracks.find((t) => t.id === String(id)) || null; },
        addTrack(track) {
            const s = ownStream(this);
            if (s.tracks.includes(needTrack(track, 'addTrack'))) return;
            s.tracks = s.tracks.concat(track);
            for (const watcher of Array.from(s.watchers)) watcher();
        },
        removeTrack(track) {
            const s = ownStream(this);
            if (!s.tracks.includes(needTrack(track, 'removeTrack'))) return;
            s.tracks = s.tracks.filter((t) => t !== track);
            for (const watcher of Array.from(s.watchers)) watcher();
        },
        clone() { return new (streamClass())(ownStream(this).tracks.map((t) => t.clone())); },
        addEventListener(type, listener, options) {
            if (missing(listener)) return;
            const { listeners } = ownStream(this);
            const key = String(type);
            if (!listeners.has(key)) listeners.set(key, new Map());
            const list = listeners.get(key);
            if (!list.has(listener)) list.set(listener, !!(options && options.once));
        },
        removeEventListener(type, listener) {
            const list = ownStream(this).listeners.get(String(type));
            if (list) list.delete(listener);
        },
        dispatchEvent(event) {
            if (!(event instanceof Event)) throw new TypeError('dispatchEvent: needs an Event');
            return dispatch(this, event);
        },
        get onaddtrack() { return ownStream(this).handlers.addtrack || null; },
        set onaddtrack(fn) { ownStream(this).handlers.addtrack = typeof fn === 'function' ? fn : null; },
        get onremovetrack() { return ownStream(this).handlers.removetrack || null; },
        set onremovetrack(fn) { ownStream(this).handlers.removetrack = typeof fn === 'function' ? fn : null; },
    };

    M.extendMediaStream = (Native) => {
        function MediaStream(init) {
            if (!new.target) throw new TypeError("MediaStream: use the 'new' operator");
            let list = [];
            if (!missing(init)) {
                list = init instanceof MediaStream ? ownStream(init).tracks.slice() : Array.from(init);
                for (const t of list) needTrack(t, 'MediaStream');
            }
            const stream = new Native();
            if (new.target !== MediaStream) Object.setPrototypeOf(stream, new.target.prototype);
            streams.set(stream, streamState(newId(), Array.from(new Set(list))));
            return stream;
        }
        MediaStream.prototype = Native.prototype;
        Object.defineProperty(MediaStream, 'length', { value: 0, configurable: true });
        Object.defineProperties(Native.prototype, Object.getOwnPropertyDescriptors(streamMembers));
        Object.defineProperty(Native.prototype, 'constructor', { value: MediaStream, writable: true, configurable: true });
        Object.defineProperty(Native.prototype, Symbol.toStringTag, { value: 'MediaStream', configurable: true });
        Stream = MediaStream;
        return MediaStream;
    };

    // ---- captureStream -----------------------------------------------------

    function method(C, name, fn) {
        if (typeof C !== 'function') return;
        Object.defineProperty(C.prototype, name, { value: fn, writable: true, enumerable: true, configurable: true });
    }

    method(g.HTMLCanvasElement, 'captureStream', function captureStream(frameRate) {
        let rate;
        if (frameRate !== undefined) {
            rate = Number(frameRate);
            if (!Number.isFinite(rate)) throw new TypeError('captureStream: the frame rate is not a number');
            if (rate < 0) throw domError('NotSupportedError', 'captureStream: the frame rate is less than 0');
        }
        const C = streamClass();
        // One that cannot be read throws here, not while it is captured.
        const probe = M.canvasFrame(this, NOTHING_SEEN, 0);
        if (probe) probe[0].close();
        return new C([makeTrack(CanvasCaptureMediaStreamTrack, new CanvasSource(this, rate), 'Canvas')]);
    });

    // The element's tracks come when its file's are known, end with it, and
    // come anew when it plays again.
    method(g.HTMLMediaElement, 'captureStream', function captureStream() {
        const element = this;
        const stream = new (streamClass())();
        let held = [];
        const begin = (tell) => {
            if (held.length) return;
            const has = M.mediaTracks(element);
            if (!has) return;
            if (has.video) held.push(makeTrack(MediaStreamTrack, new ElementPictures(element), 'Video'));
            if (has.audio) held.push(makeTrack(MediaStreamTrack, new ElementSound(element), 'Audio'));
            for (const t of held) {
                if (tell) change(stream, t, true);
                else stream.addTrack(t);
            }
        };
        const end = () => {
            const over = held;
            held = [];
            for (const t of over) {
                tracks.get(t).source.end();
                change(stream, t, false);
            }
        };
        element.addEventListener('loadedmetadata', () => begin(true));
        element.addEventListener('play', () => begin(true));
        element.addEventListener('ended', end);
        element.addEventListener('emptied', end);
        if (element.readyState >= 1 && !element.ended) begin(false);
        return stream;
    });

    // For the recorder, for playing streams, and for what comes over WebRTC.
    M.capture = {
        ownTrack, ownStream, streamClass, take, leave, now,
        Source, Microphone, MediaStreamTrack, makeTrack, endTrack, mute, change, eachFrame,
    };
    M.resetCapture = () => {
        running.clear();
        polls.clear();
        alarm = 0;
        M.onFrame(null);
    };

    Object.assign(g, { MediaStreamTrack, CanvasCaptureMediaStreamTrack, MediaStreamTrackEvent });
})();
