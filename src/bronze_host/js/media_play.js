// A MediaStream that is heard and seen: srcObject of <audio> and <video>, and
// what createMediaStreamSource() plays (docs/media-recorder-api.js).
//
// Once a frame each element that shows a stream is looked at (host_media_play.cpp
// has the native half): while it plays, its pictures are those of the stream's
// first video track, and each audio track has a sound of its own, unless the
// page chose others of them (media_tracks.js). A source that
// feeds a sound by itself has attach(track, sound), which returns what ends it;
// from the others what they give is taken and put in.
(function () {
    'use strict';

    const g = globalThis;
    const M = g.__bro_media;
    const { report } = M.shared;
    const { ownTrack, ownStream, streamClass, take, leave, Microphone, eachFrame } = M.capture;

    // How far behind it is played: what is taken once a frame needs more than
    // what a thread puts in as it comes.
    const TAKEN_LEAD = 0.05, FED_LEAD = 0.015, FED_LEAST = 0.004;

    function feed(track, element) {
        const { source } = ownTrack(track);
        const sound = source.attach ? M.playSound(element, FED_LEAD, FED_LEAST) : M.playSound(element, TAKEN_LEAD, TAKEN_LEAD);
        if (!sound) return null;
        let stop;
        if (source.attach) {
            stop = source.attach(track, sound);
        } else {
            const taker = (what) => sound.put(what.samples, what.channels, what.rate);
            take(track, taker);
            stop = () => leave(track, taker);
        }
        return {
            sound,
            end() {
                stop();
                sound.close();
            },
        };
    }

    // The sounds of `wanted`, and of no other track, in `sounds`.
    function match(sounds, wanted, element) {
        for (const [track, s] of Array.from(sounds)) {
            if (wanted.includes(track)) continue;
            sounds.delete(track);
            s.end();
        }
        for (const track of wanted) {
            let s = sounds.get(track);
            if (!s) {
                if (!(s = feed(track, element))) continue;
                sounds.set(track, s);
            }
            s.sound.enable(track.enabled);
        }
    }

    const live = (stream, kind) => ownStream(stream).tracks.filter((t) => t.kind === kind && t.readyState === 'live');

    // ---- elements ----------------------------------------------------------

    const GONE = 0, PLAYING = 2;   // of M.playState
    const players = new Set();
    const playerOf = new WeakMap();   // element -> its player

    function leavePicture(p) {
        if (!p.picture) return;
        leave(p.picture.track, p.picture.taker);
        p.picture = null;
    }

    function drop(p) {
        players.delete(p);
        leavePicture(p);
        match(p.sounds, [], null);
        eachFrame(pollPlayers, players.size > 0);
    }

    function poll(p, time) {
        const element = p.ref.deref();
        const state = element ? M.playState(element) : GONE;
        if (state === GONE) return drop(p);
        const playing = state === PLAYING;
        if (playing && p.last) p.played += (time - p.last) / 1e6;
        p.last = time;

        // Those the page chose, once it has asked for the lists of them.
        const on = M.shared.streamChoice ? M.shared.streamChoice(element) : null;
        const chosen = (kind) => live(p.stream, kind).filter((t) => !on || on.includes(t));
        const video = chosen('video')[0];
        if (video !== p.video) {
            p.video = video;
            p.shown = false;
        }
        if (on && !video && live(p.stream, 'video').length) M.playShow(element, null);
        const has = ownStream(p.stream).tracks.length > 0;
        if (has) p.known = true;
        const over = p.known && !p.stream.active;
        M.playTime(element, p.played, p.known, !!video, over);

        // Paused it still shows a first picture.
        const track = video && !over && (playing || !p.shown) ? video : null;
        if (p.picture && p.picture.track !== track) leavePicture(p);
        if (track && !p.picture) {
            const taker = (what) => {
                p.shown = true;
                M.playShow(element, what.frame);
            };
            p.picture = { track, taker };
            take(track, taker);
        }
        match(p.sounds, playing ? chosen('audio') : [], element);
    }

    // For media_tracks.js: the live tracks of the stream an element shows, null
    // when it shows none, and another choice of them taken up at once.
    M.shared.streamTracks = (element) => {
        const p = playerOf.get(element);
        return p ? ownStream(p.stream).tracks.filter((t) => t.readyState === 'live') : null;
    };
    M.shared.streamChosen = (element) => {
        const p = playerOf.get(element);
        if (p && players.has(p)) poll(p, M.capture.now());
    };

    function pollPlayers(time) {
        for (const p of Array.from(players)) {
            try {
                poll(p, time);
            } catch (e) {
                report(e);
                drop(p);
            }
        }
    }

    // What else srcObject takes goes by a blob: URL here: {url, end()}, and
    // null for what it does not take. (media_source.js has the first two.)
    const givenTo = new WeakMap();   // element -> {stream, url, end}
    const nothing = () => {};
    function urlOf(object) {
        const url = M.shared.sourceUrl(object);
        if (url) return { url, end: nothing };
        if (!(object instanceof g.Blob)) return null;
        const made = g.URL.createObjectURL(object);
        return { url: made, end: () => g.URL.revokeObjectURL(made) };
    }
    M.shared.givenUrl = (element) => { const given = givenTo.get(element); return given ? given.url : ''; };

    if (typeof g.HTMLMediaElement === 'function') {
        Object.defineProperty(g.HTMLMediaElement.prototype, 'srcObject', {
            enumerable: true,
            configurable: true,
            get() {
                const p = playerOf.get(this) || givenTo.get(this);
                return p ? p.stream : null;
            },
            set(stream) {
                const none = stream === null || stream === undefined;
                const source = none ? null : urlOf(stream);
                if (!none && !source && !(stream instanceof streamClass())) {
                    throw new TypeError('srcObject: needs a MediaStream, a MediaSource, its handle, a Blob or null');
                }
                const old = playerOf.get(this), had = givenTo.get(this);
                if (old) {
                    playerOf.delete(this);
                    drop(old);
                }
                givenTo.delete(this);
                if (old && (none || source)) M.playEnd(this);
                if (source) givenTo.set(this, { stream, url: source.url, end: source.end });
                if (source || had) M.playGiven(this, source ? source.url : '');
                if (had) had.end();
                if (source) return;
                if (none) {
                    if ((old || had) && this.getAttribute('src')) this.load();
                    return;
                }
                M.playBegin(this);
                const p = {
                    ref: new WeakRef(this), stream, picture: null, sounds: new Map(),
                    played: 0, last: 0, known: false, shown: false, video: undefined,
                };
                playerOf.set(this, p);
                players.add(p);
                eachFrame(pollPlayers, true);
                poll(p, M.capture.now());
            },
        });
    }

    // ---- createMediaStreamSource -------------------------------------------

    const graphs = new Set();

    function pollGraphs() {
        for (const s of Array.from(graphs)) {
            try {
                match(s.sounds, live(s.stream, 'audio').filter((t) => s.tracks.includes(t)), null);
                for (const { sound } of s.sounds.values()) sound.follow(s.output);
                if (!s.sounds.size) graphs.delete(s);
            } catch (e) {
                report(e);
                graphs.delete(s);
            }
        }
        eachFrame(pollGraphs, graphs.size > 0);
    }

    // What the graph's node writes its level to; null for the microphone's own
    // stream, which the graph has from the engine. A node has the tracks the
    // stream has now.
    M.graphSound = (stream) => {
        const tracks = live(stream, 'audio');
        if (tracks.length && tracks.every((t) => ownTrack(t).source instanceof Microphone)) return null;
        const s = { stream, tracks, output: M.playOutput(), sounds: new Map() };
        if (tracks.length) {
            graphs.add(s);
            pollGraphs();
        }
        return s.output;
    };

    M.resetPlay = () => {
        players.clear();
        graphs.clear();
    };
})();
