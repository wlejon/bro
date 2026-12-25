// audioTracks and videoTracks: AudioTrack, VideoTrack and their lists, on media
// elements and on SourceBuffers, which share the tracks they have in common.
//
// Of a file, the element's tracks are what `trackInfos(element)` says, in the
// file's order; `chooseTracks` plays one picture or none, and any sounds. Of a
// MediaStream (srcObject) they are its tracks', which media_play.js plays. Of a
// MediaSource they are its buffers' (`M.shared.sourceTracks`, which
// media_source.js sets), and it does the choosing.
//
// An element's lists are made when a page first asks for them: before that
// nobody could have heard of its tracks or changed them.
(function () {
    'use strict';

    const g = globalThis;
    const M = g.__bro_media;
    const { fire, tag, handler } = M.shared;
    const lists = new WeakMap(), tracks = new WeakMap(), medias = new WeakMap();
    const MADE = {};   // only this file constructs these

    function own(map, object) {
        const s = map.get(object);
        if (!s) throw new TypeError('Illegal invocation');
        return s;
    }
    function legal(key) {
        if (key !== MADE) throw new TypeError('Illegal constructor');
    }
    const later = (work) => { g.setTimeout(work, 0); };

    // ---- a track -----------------------------------------------------------
    //
    // t: {object, picture, id, label, language, kind, on, buffer, groups, mates}.
    // `on` is `enabled` or `selected`; `groups` are those whose lists it is in;
    // `mates()` are all the tracks of the resource.

    class AudioTrack {
        constructor(key) { legal(key); }
        get enabled() { return own(tracks, this).on; }
        set enabled(v) { turn(own(tracks, this), !!v); }
    }
    class VideoTrack {
        constructor(key) { legal(key); }
        get selected() { return own(tracks, this).on; }
        set selected(v) { turn(own(tracks, this), !!v); }
    }
    for (const Kind of [AudioTrack, VideoTrack]) {
        for (const name of ['id', 'kind', 'label', 'language']) {
            Object.defineProperty(Kind.prototype, name, {
                enumerable: true, configurable: true,
                get() { return own(tracks, this)[name]; },
            });
        }
        Object.defineProperty(Kind.prototype, 'sourceBuffer', {
            enumerable: true, configurable: true,
            get() { return own(tracks, this).buffer; },
        });
    }
    tag(AudioTrack, 'AudioTrack');
    tag(VideoTrack, 'VideoTrack');

    // Tracks of {id, picture, first, language}. The `first` of a kind is what plays.
    function makeTracks(infos, buffer, mates) {
        return infos.map((info) => {
            const object = new (info.picture ? VideoTrack : AudioTrack)(MADE);
            const t = {
                object, picture: info.picture, id: String(info.id), label: '', language: info.language === 'und' ? '' : info.language,
                kind: info.first ? 'main' : '', on: info.first, buffer, groups: new Set(), mates,
            };
            tracks.set(object, t);
            return t;
        });
    }

    // Which of these play: the picture, 0 for none, then every sound.
    function chosen(all) {
        const ids = (picture) => all.filter((t) => t.on && t.picture === picture).map((t) => Number(t.id));
        return [ids(true)[0] || 0, ...ids(false)];
    }

    function turn(t, on) {
        if (t.on === on) return;
        t.on = on;
        const changed = new Set(t.groups);
        // One picture is shown at a time.
        if (on && t.picture && t.groups.size) {
            for (const other of t.mates()) {
                if (other === t || !other.picture || !other.on) continue;
                other.on = false;
                for (const group of other.groups) changed.add(group);
            }
        }
        for (const group of changed) noteChange(group, t.picture);
        for (const group of changed) group.changed();
    }

    // ---- the lists -----------------------------------------------------------
    //
    // A group is the two lists of one owner: {audio, video, sync, changed, telling}.

    class AudioTrackList extends EventTarget {
        constructor(key, group) {
            super();
            begin(this, key, group);
        }
    }
    class VideoTrackList extends EventTarget {
        constructor(key, group) {
            super();
            begin(this, key, group);
        }
        get selectedIndex() { return current(this).findIndex((t) => t.on); }
    }
    function begin(list, key, group) {
        legal(key);
        lists.set(list, { group, items: [] });
    }
    function current(object) {
        own(lists, object).group.sync();
        return lists.get(object).items;
    }
    for (const Kind of [AudioTrackList, VideoTrackList]) {
        Object.defineProperties(Kind.prototype, {
            length: { enumerable: true, configurable: true, get() { return current(this).length; } },
            getTrackById: {
                enumerable: true, configurable: true, writable: true,
                value: function getTrackById(id) {
                    const name = String(id), found = current(this).find((t) => t.id === name);
                    return found ? found.object : null;
                },
            },
            [Symbol.iterator]: {
                configurable: true, writable: true,
                value: function values() { return current(this).map((t) => t.object)[Symbol.iterator](); },
            },
        });
        for (const type of ['change', 'addtrack', 'removetrack']) handler(Kind, type);
    }
    tag(AudioTrackList, 'AudioTrackList');
    tag(VideoTrackList, 'VideoTrackList');

    const listOf = (group, picture) => (picture ? group.video : group.audio);

    // `sync()` brings the lists up to date, `changed()` hears that a track was turned on or off.
    function makeTrackGroup(sync, changed) {
        const group = { audio: null, video: null, sync, changed, telling: new Set() };
        group.audio = new AudioTrackList(MADE, group);
        group.video = new VideoTrackList(MADE, group);
        return group;
    }

    // `change`, once for all that changed in a task.
    function noteChange(group, picture) {
        if (group.telling.has(picture)) return;
        group.telling.add(picture);
        later(() => {
            group.telling.delete(picture);
            fire(listOf(group, picture), 'change');
        });
    }

    // (A worker has no TrackEvent.)
    const trackEvent = (type, t) => (g.TrackEvent ? new g.TrackEvent(type, { track: t.object })
        : Object.defineProperty(new Event(type), 'track', { value: t.object, enumerable: true }));

    // The lists made these tracks. `quiet`: they were there before anybody asked.
    function setTracks(group, all, quiet) {
        for (const picture of [false, true]) {
            const object = listOf(group, picture), list = lists.get(object);
            const before = list.items, now = all.filter((t) => t.picture === picture);
            if (before.length === now.length && before.every((t, i) => t === now[i])) continue;
            for (let i = now.length; i < before.length; i++) delete object[i];
            now.forEach((t, i) => Object.defineProperty(object, i, { value: t.object, enumerable: true, configurable: true }));
            list.items = now;
            for (const t of before) {
                if (now.includes(t)) continue;
                t.groups.delete(group);
                later(() => fire(object, trackEvent('removetrack', t)));
                if (t.on) noteChange(group, picture);
            }
            for (const t of now) {
                if (before.includes(t)) continue;
                t.groups.add(group);
                if (!quiet) later(() => fire(object, trackEvent('addtrack', t)));
            }
        }
    }

    // A buffer's tracks are gone, from its lists and the element's.
    function dropTracks(all) {
        for (const t of all) t.buffer = null;
        const groups = new Set();
        for (const t of all) for (const group of t.groups) groups.add(group);
        for (const group of groups) group.sync();
    }

    // ---- a media element's ---------------------------------------------------

    function groupOf(element) {
        const had = medias.get(element);
        if (had) return had.group;
        const m = { group: null, said: '', own: [], streamed: [] };
        const sync = () => setTracks(m.group, tracksOf(m, element), false);
        m.group = makeTrackGroup(sync, () => {
            if (m.streamed.length) M.shared.streamChosen(element);
            else if (m.own.length) M.chooseTracks(element, ...chosen(m.own));
        });
        medias.set(element, m);
        setTracks(m.group, tracksOf(m, element), true);
        for (const type of ['loadedmetadata', 'emptied']) element.addEventListener(type, sync, { capture: true });
        return m.group;
    }

    // Those of a MediaStream, one for each of its live tracks (`source`). Every
    // sound is on at first, and the first picture, which is also what follows
    // when the picture that was on is gone.
    function streamed(m, live) {
        const before = m.streamed;
        if (before.length === live.length && before.every((t, i) => t.source === live[i])) return before;
        const now = live.map((source) => {
            const had = before.find((t) => t.source === source);
            if (had) return had;
            const picture = source.kind === 'video';
            const [t] = makeTracks([{ id: source.id, picture, first: !picture, language: '' }], null, () => m.streamed);
            return Object.assign(t, { source, kind: 'main', label: source.label });
        });
        m.streamed = now;
        const shown = before.filter((t) => t.picture);
        if (!shown.length || shown.some((t) => t.on && !now.includes(t))) {
            const first = now.find((t) => t.picture);
            if (first) first.on = true;
        }
        return now;
    }

    // Which MediaStreamTracks play; null before anybody asked for the lists.
    M.shared.streamChoice = (element) => {
        const m = medias.get(element);
        if (!m) return null;
        m.group.sync();
        return m.streamed.filter((t) => t.on).map((t) => t.source);
    };

    // The tracks of the element's resource, the same objects for as long as it has it.
    function tracksOf(m, element) {
        const live = M.shared.streamTracks(element);
        if (live) {
            m.said = '';
            m.own = [];
            return streamed(m, live);
        }
        m.streamed = [];
        const theirs = element.readyState > 0 ? M.shared.sourceTracks(element) : [];
        if (theirs) {
            m.said = '';
            m.own = [];
            return theirs;
        }
        const infos = M.trackInfos(element);
        const said = element.currentSrc + ' ' + infos.map((info) => info.id).join();
        if (said !== m.said) {
            m.said = said;
            const all = makeTracks(infos, null, () => all);
            m.own = all;
        }
        return m.own;
    }

    // (A worker has the tracks of its SourceBuffers, and no elements.)
    for (const [name, picture] of g.HTMLMediaElement ? [['audioTracks', false], ['videoTracks', true]] : []) {
        Object.defineProperty(g.HTMLMediaElement.prototype, name, {
            enumerable: true,
            configurable: true,
            get() {
                if (!(this instanceof g.HTMLMediaElement)) throw new TypeError('Illegal invocation');
                const group = groupOf(this);
                group.sync();
                return listOf(group, picture);
            },
        });
    }

    // For media_source.js, which has a group for each of its buffers.
    Object.assign(M.shared, { makeTracks, makeTrackGroup, setTracks, dropTracks, chosen });

    Object.assign(g, { AudioTrack, AudioTrackList, VideoTrack, VideoTrackList });
})();
