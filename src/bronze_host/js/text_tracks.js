// Text tracks (docs/text-track-api.js): <track>, addTextTrack, TextTrack and
// its lists, cues, and what the time of a media element makes of them.
//
// A media element's tracks are those of its <track> children, in tree order,
// then the added ones. They are compared with the children whenever a page
// asks, and in a task after a change (host_text_tracks.cpp says of one). While
// the element plays its cues are looked at once a frame, and at the element's
// own events: what a cue is told goes into one queue, in the order of the
// times, and is told at once from there, or in a task after a script's change.
(function () {
    'use strict';

    const g = globalThis;
    const M = g.__bro_media;
    const { domError, report, tag, handler } = M.shared;
    const { eachFrame } = M.capture;

    const MADE = {};   // only this file constructs a TextTrack and the lists
    const KINDS = ['subtitles', 'captions', 'descriptions', 'chapters', 'metadata'];
    const MODES = ['disabled', 'hidden', 'showing'];
    const NONE = 0, LOADING = 1, LOADED = 2, FAILED = 3;
    const RESTYLE_US = 500000;   // how often a shown cue is styled again: a style sheet may have changed

    const tracks = new WeakMap(), trackLists = new WeakMap(), cueLists = new WeakMap();
    const cues = new WeakMap(), regions = new WeakMap();
    const medias = new WeakMap();        // media element -> its state
    const elementTracks = new WeakMap(); // <track> -> its track's state
    const awake = new Set();             // the medias that are looked at each frame
    let made = 0;

    function own(map, object) {
        const s = map.get(object);
        if (!s) throw new TypeError('Illegal invocation');
        return s;
    }
    function illegal(key) {
        if (key !== MADE) throw new TypeError('Illegal constructor');
    }
    const later = (fn) => { g.setTimeout(fn, 0); };

    function fire(target, event) {
        if (typeof event !== 'string' || !(target instanceof g.Element)) return M.shared.fire(target, event);
        try {
            target.dispatchEvent({ type: event, isTrusted: true });
        } catch (e) {
            report(e);
        }
    }

    function finite(v, what) {
        const n = Number(v);
        if (!Number.isFinite(n)) throw new TypeError(what + ': not a finite number');
        return n;
    }
    function percent(v, what) {
        const n = finite(v, what);
        if (n < 0 || n > 100) throw domError('IndexSizeError', what + ': ' + n + ' is not between 0 and 100');
        return n;
    }
    function endOf(v) {
        const n = Number(v);
        if (Number.isNaN(n) || n === -Infinity) throw new TypeError('endTime: not a time');
        return n;
    }

    // ---- regions -----------------------------------------------------------

    class VTTRegion {
        constructor() {
            regions.set(this, {
                object: this, id: '', width: 100, lines: 3, regionAnchor: [0, 100], viewportAnchor: [0, 100], scroll: '',
            });
        }
        get id() { return own(regions, this).id; }
        set id(v) { own(regions, this).id = String(v); }
        get width() { return own(regions, this).width; }
        set width(v) { own(regions, this).width = percent(v, 'VTTRegion.width'); }
        get lines() { return own(regions, this).lines; }
        set lines(v) { own(regions, this).lines = Number(v) >>> 0; }
        get regionAnchorX() { return own(regions, this).regionAnchor[0]; }
        set regionAnchorX(v) { own(regions, this).regionAnchor[0] = percent(v, 'VTTRegion.regionAnchorX'); }
        get regionAnchorY() { return own(regions, this).regionAnchor[1]; }
        set regionAnchorY(v) { own(regions, this).regionAnchor[1] = percent(v, 'VTTRegion.regionAnchorY'); }
        get viewportAnchorX() { return own(regions, this).viewportAnchor[0]; }
        set viewportAnchorX(v) { own(regions, this).viewportAnchor[0] = percent(v, 'VTTRegion.viewportAnchorX'); }
        get viewportAnchorY() { return own(regions, this).viewportAnchor[1]; }
        set viewportAnchorY(v) { own(regions, this).viewportAnchor[1] = percent(v, 'VTTRegion.viewportAnchorY'); }
        get scroll() { return own(regions, this).scroll; }
        set scroll(v) {
            const s = String(v);
            if (s === '' || s === 'up') own(regions, this).scroll = s;
        }
    }
    tag(VTTRegion, 'VTTRegion');

    function regionObject(r) {
        if (r && !r.object) {
            const object = new VTTRegion();
            r.object = object;
            regions.set(object, r);
        }
        return r ? r.object : null;
    }

    // ---- cues --------------------------------------------------------------

    class TextTrackCue extends EventTarget {
        constructor(key, state) {
            super();
            illegal(key);
            state.object = this;
            state.track = null;
            state.active = false;
            state.serial = ++made;
            state.version = 0;
            cues.set(this, state);
        }
        get track() {
            const t = own(cues, this).track;
            return t ? t.object : null;
        }
        get id() { return own(cues, this).id; }
        set id(v) { changeCue(this, 'id', String(v)); }
        get startTime() { return own(cues, this).start; }
        set startTime(v) { changeCue(this, 'start', finite(v, 'TextTrackCue.startTime')); }
        get endTime() { return own(cues, this).end; }
        set endTime(v) { changeCue(this, 'end', endOf(v)); }
        get pauseOnExit() { return own(cues, this).pauseOnExit; }
        set pauseOnExit(v) { own(cues, this).pauseOnExit = !!v; }
    }
    tag(TextTrackCue, 'TextTrackCue');
    for (const type of ['enter', 'exit']) handler(TextTrackCue, type);

    const newCue = (start, end, text) => ({
        id: '', start, end, text, region: null, vertical: '', snapToLines: true, line: 'auto', lineAlign: 'start',
        position: 'auto', positionAlign: 'auto', size: 100, align: 'center', pauseOnExit: false,
    });

    // One of `names` as the enumeration takes it: any other value changes nothing.
    function changeName(object, key, v, names) {
        const s = String(v);
        if (names.includes(s)) changeCue(object, key, s);
        else own(cues, object);
    }

    class VTTCue extends TextTrackCue {
        constructor(startTime, endTime, text) {
            const state = arguments[3];   // a file's, with MADE before it
            if (startTime === MADE) {
                super(MADE, state);
                return;
            }
            if (arguments.length < 3) throw new TypeError('VTTCue: needs a start time, an end time and a text');
            super(MADE, newCue(finite(startTime, 'VTTCue startTime'), endOf(endTime), String(text)));
        }
        get region() { return regionObject(own(cues, this).region); }
        set region(v) {
            const none = v === null || v === undefined;
            if (!none && !regions.has(v)) throw new TypeError('VTTCue.region: needs a VTTRegion or null');
            changeCue(this, 'region', none ? null : regions.get(v));
        }
        get vertical() { return own(cues, this).vertical; }
        set vertical(v) { changeName(this, 'vertical', v, ['', 'rl', 'lr']); }
        get snapToLines() { return own(cues, this).snapToLines; }
        set snapToLines(v) { changeCue(this, 'snapToLines', !!v); }
        get line() { return own(cues, this).line; }
        set line(v) { changeCue(this, 'line', numberOrAuto(v, finite, 'VTTCue.line')); }
        get lineAlign() { return own(cues, this).lineAlign; }
        set lineAlign(v) { changeName(this, 'lineAlign', v, ['start', 'center', 'end']); }
        get position() { return own(cues, this).position; }
        set position(v) { changeCue(this, 'position', numberOrAuto(v, percent, 'VTTCue.position')); }
        get positionAlign() { return own(cues, this).positionAlign; }
        set positionAlign(v) { changeName(this, 'positionAlign', v, ['line-left', 'center', 'line-right', 'auto']); }
        get size() { return own(cues, this).size; }
        set size(v) { changeCue(this, 'size', percent(v, 'VTTCue.size')); }
        get align() { return own(cues, this).align; }
        set align(v) { changeName(this, 'align', v, ['start', 'center', 'end', 'left', 'right']); }
        get text() { return own(cues, this).text; }
        set text(v) { changeCue(this, 'text', v === null ? '' : String(v)); }
        getCueAsHTML() { return M.vtt.fragment(M.vtt.cueNodes(own(cues, this).text)); }
    }
    tag(VTTCue, 'VTTCue');

    function numberOrAuto(v, read, what) {
        const primitive = v !== null && typeof v === 'object' ? String(v) : v;
        if (typeof primitive !== 'string') return read(primitive, what);
        if (primitive !== 'auto') throw new TypeError(what + ': needs a number or "auto"');
        return 'auto';
    }

    function changeCue(object, key, value) {
        const c = own(cues, object);
        if (c[key] === value) return;
        c[key] = value;
        c.version++;
        if (!c.track) return;
        if (key === 'start' || key === 'end') c.track.sorted = false;
        touched(c.track);
    }

    // ---- a track's cues ----------------------------------------------------

    class TextTrackCueList {
        constructor(key) { illegal(key); }
        get length() { return itemsOf(this).length; }
        getCueById(id) {
            const name = String(id);
            const found = name && itemsOf(this).find((c) => c.id === name);
            return found ? found.object : null;
        }
        [Symbol.iterator]() { return itemsOf(this).map((c) => c.object)[Symbol.iterator](); }
    }
    tag(TextTrackCueList, 'TextTrackCueList');

    const itemsOf = (list) => own(cueLists, list)();

    // The index a property name is, or -1. (-1, 1.5 and names are ordinary.)
    function indexOf(key) {
        if (typeof key !== 'string') return -1;
        const n = Number(key);
        return n >= 0 && n < 4294967295 && String(Math.trunc(n)) === key ? n : -1;
    }

    // A list that is what `items()` gives when it is looked at.
    function cueList(items) {
        const at = (key) => {
            const i = indexOf(key);
            const c = i < 0 ? undefined : items()[i];
            return c && c.object;
        };
        const list = new Proxy(new TextTrackCueList(MADE), {
            get: (target, key, receiver) => (indexOf(key) >= 0 ? at(key) : Reflect.get(target, key, receiver)),
            has: (target, key) => (indexOf(key) >= 0 ? !!at(key) : Reflect.has(target, key)),
            set: (target, key, value, receiver) => (indexOf(key) >= 0 ? false : Reflect.set(target, key, value, receiver)),
            defineProperty: (target, key, d) => (indexOf(key) >= 0 ? false : Reflect.defineProperty(target, key, d)),
            deleteProperty: (target, key) => (indexOf(key) >= 0 ? !at(key) : Reflect.deleteProperty(target, key)),
            ownKeys: (target) => items().map((c, i) => String(i)).concat(Reflect.ownKeys(target)),
            getOwnPropertyDescriptor(target, key) {
                if (indexOf(key) < 0) return Reflect.getOwnPropertyDescriptor(target, key);
                const value = at(key);
                return value && { value, writable: false, enumerable: true, configurable: true };
            },
        });
        cueLists.set(list, items);
        return list;
    }

    const order = (a, b) => a.start - b.start || (a.end === b.end ? 0 : b.end - a.end) || a.added - b.added;

    function sorted(t) {
        if (!t.sorted) {
            t.cues.sort(order);
            t.sorted = true;
        }
        return t.cues;
    }

    function putCue(t, c) {
        c.track = t;
        c.active = false;
        c.added = ++made;
        const last = t.cues[t.cues.length - 1];
        if (last && order(last, c) > 0) t.sorted = false;
        t.cues.push(c);
    }

    function takeCue(t, c) {
        t.cues.splice(t.cues.indexOf(c), 1);
        c.track = null;
        c.active = false;
    }

    function clearCues(t) {
        for (const c of t.cues) {
            c.track = null;
            c.active = false;
        }
        t.cues.length = 0;
        t.styles = [];
        t.sorted = true;
    }

    // ---- a track -----------------------------------------------------------

    class TextTrack extends EventTarget {
        constructor(key) {
            super();
            illegal(key);
        }
        get kind() { return kindOf(own(tracks, this)); }
        get label() { return said(own(tracks, this), 'label'); }
        get language() { return said(own(tracks, this), 'srclang'); }
        get id() {
            const t = own(tracks, this);
            return t.element ? t.element.id : '';
        }
        get inBandMetadataTrackDispatchType() {
            own(tracks, this);
            return '';
        }
        get mode() { return own(tracks, this).mode; }
        set mode(v) {
            const t = own(tracks, this), mode = String(v);
            if (!MODES.includes(mode)) return;
            t.configured = true;
            setMode(t, mode);
        }
        get cues() {
            const t = own(tracks, this);
            syncTrack(t);
            return t.mode === 'disabled' ? null : t.list;
        }
        get activeCues() {
            const t = own(tracks, this);
            syncTrack(t);
            return t.mode === 'disabled' ? null : t.activeList;
        }
        addCue(cue) {
            const t = own(tracks, this), c = cues.get(cue);
            if (!c) throw new TypeError('TextTrack.addCue: needs a TextTrackCue');
            syncTrack(t);
            if (c.track) {
                const old = c.track;
                takeCue(old, c);
                if (old !== t) touched(old);
            }
            putCue(t, c);
            touched(t);
        }
        removeCue(cue) {
            const t = own(tracks, this), c = cues.get(cue);
            if (!c) throw new TypeError('TextTrack.removeCue: needs a TextTrackCue');
            syncTrack(t);
            if (c.track !== t) throw domError('NotFoundError', 'TextTrack.removeCue: the cue is not in this track');
            takeCue(t, c);
            touched(t);
        }
    }
    tag(TextTrack, 'TextTrack');
    handler(TextTrack, 'cuechange');

    function newTrack(fields) {
        const object = new TextTrack(MADE);
        const t = Object.assign({
            object, element: null, kind: '', label: '', srclang: '', mode: 'disabled', media: null, configured: false,
            status: NONE, load: null, src: null, cues: [], sorted: true, styles: [], list: null, activeList: null,
        }, fields);
        t.list = cueList(() => sorted(t));
        t.activeList = cueList(() => {
            if (t.media) look(t.media);
            return sorted(t).filter((c) => c.active);
        });
        tracks.set(object, t);
        return t;
    }

    function kindOf(t) {
        if (!t.element) return t.kind;
        const kind = t.element.getAttribute('kind');
        if (kind === null) return 'subtitles';
        const lower = kind.replace(/[A-Z]/g, (c) => c.toLowerCase());
        return KINDS.includes(lower) ? lower : 'metadata';
    }
    const said = (t, name) => (t.element ? t.element.getAttribute(name) || '' : t[name]);

    function setMode(t, mode) {
        if (t.mode === mode) return;
        t.mode = mode;
        if (mode === 'disabled') for (const c of t.cues) c.active = false;
        const m = t.media;
        if (m) {
            if (!m.changeTold) {
                m.changeTold = true;
                later(() => {
                    m.changeTold = false;
                    fire(m.list, 'change');
                });
            }
            begin(t);
        }
        touched(t);
    }

    // ---- a media element's tracks ------------------------------------------

    class TextTrackList extends EventTarget {
        constructor(key) {
            super();
            illegal(key);
        }
        get length() {
            const l = own(trackLists, this);
            syncMedia(l.media);
            return l.items.length;
        }
        getTrackById(id) {
            const l = own(trackLists, this), name = String(id);
            syncMedia(l.media);
            const found = l.items.find((t) => t.object.id === name);
            return found ? found.object : null;
        }
        [Symbol.iterator]() {
            const l = own(trackLists, this);
            syncMedia(l.media);
            return l.items.map((t) => t.object)[Symbol.iterator]();
        }
    }
    tag(TextTrackList, 'TextTrackList');
    for (const type of ['change', 'addtrack', 'removetrack']) handler(TextTrackList, type);

    function setItems(m, items) {
        const l = trackLists.get(m.list);
        for (let i = items.length; i < l.items.length; i++) delete m.list[i];
        items.forEach((t, i) => {
            Object.defineProperty(m.list, i, { value: t.object, enumerable: true, configurable: true });
        });
        l.items = items;
    }
    const itemsIn = (m) => trackLists.get(m.list).items;

    const isMedia = (el) => el instanceof g.HTMLMediaElement;

    function mediaOf(element) {
        let m = medias.get(element);
        if (m) return m;
        const list = new TextTrackList(MADE);
        m = {
            element, list, added: [], queue: [], started: false, jumped: true, last: 0, counted: false, wanted: false,
            selecting: false, waiting: false, changeTold: false, shown: false, again: Infinity, styledAt: 0,
        };
        trackLists.set(list, { media: m, items: [] });
        medias.set(element, m);
        const on = (type, fn) => element.addEventListener(type, () => {
            try { fn(); } catch (e) { report(e); }
        }, { capture: true });
        const run = () => {
            look(m);
            tell(m);
            attend(m);
        };
        for (const type of ['play', 'playing', 'timeupdate', 'pause']) on(type, run);
        on('seeking', () => { m.jumped = true; });
        on('seeked', () => {
            m.jumped = m.started = true;
            run();
        });
        on('emptied', () => {
            m.started = false;
            m.jumped = true;
            run();
        });
        return m;
    }

    const stateOf = (element) => {
        let t = elementTracks.get(element);
        if (!t) {
            t = newTrack({ element, src: element.getAttribute('src') });
            elementTracks.set(element, t);
        }
        return t;
    };

    function childTracks(element) {
        const found = [];
        for (let n = element.firstElementChild; n; n = n.nextElementSibling) {
            if (n instanceof g.HTMLTrackElement) found.push(stateOf(n));
        }
        return found;
    }

    // The list made what the element's children say. New tracks are chosen among
    // in a task, as a parser's are, so that a script may say its modes first.
    function syncMedia(m) {
        const children = childTracks(m.element);
        const now = children.concat(m.added), before = itemsIn(m);
        if (now.length === before.length && now.every((t, i) => t === before[i])) return;
        for (const t of children) if (t.media && t.media !== m) syncMedia(t.media);
        setItems(m, now);
        for (const t of before) if (!now.includes(t)) left(m, t);
        for (const t of now) if (!before.includes(t)) joined(m, t);
        if (!m.selecting && children.some((t) => !before.includes(t))) {
            m.selecting = true;
            later(() => {
                m.selecting = false;
                syncMedia(m);
                select(m);
                tellWaiting(m);
            });
        }
        tellWaiting(m);
        touchedMedia(m);
    }

    function joined(m, t) {
        t.media = m;
        later(() => fire(m.list, new g.TrackEvent('addtrack', { track: t.object })));
        begin(t);
    }

    function left(m, t) {
        if (t.media === m) t.media = null;
        for (const c of t.cues) c.active = false;
        later(() => fire(m.list, new g.TrackEvent('removetrack', { track: t.object })));
    }

    // Before anything is said of an element's track: its parent, and its source.
    function syncTrack(t) {
        if (!t.element) return;
        const parent = t.element.parentNode;
        if (t.media && t.media.element !== parent) syncMedia(t.media);
        if (parent && isMedia(parent)) syncMedia(mediaOf(parent));
        const src = t.element.getAttribute('src');
        if (src === t.src) return;
        t.src = src;
        clearCues(t);
        if (t.load) {
            const element = t.element;
            t.load = null;
            later(() => fire(element, 'error'));
        }
        t.status = NONE;
        begin(t);
        touched(t);
    }

    // The tracks a page asked for with `default`, where no script said a mode.
    function select(m) {
        const items = itemsIn(m);
        for (const kinds of [['subtitles', 'captions'], ['descriptions']]) {
            const some = items.filter((t) => kinds.includes(kindOf(t)));
            if (some.some((t) => t.mode === 'showing')) continue;
            const first = some.find(byDefault);
            if (first) setMode(first, 'showing');
        }
        for (const t of items) {
            if (['chapters', 'metadata'].includes(kindOf(t)) && byDefault(t)) setMode(t, 'hidden');
        }
    }
    const byDefault = (t) => t.element && t.mode === 'disabled' && !t.configured && t.element.hasAttribute('default');

    // ---- loading -----------------------------------------------------------

    // Loads an element's track, if it is wanted and has not been.
    function begin(t) {
        if (!t.element || t.load || t.status !== NONE || t.mode === 'disabled' || !t.media) return;
        const load = t.load = {};
        g.queueMicrotask(() => {
            if (t.load !== load) return;
            t.status = LOADING;
            keep(t.media, load);
            fetchTrack(t).then((file) => {
                if (t.load === load) ended(t, file);
            }, () => {
                if (t.load === load) ended(t, null);
            }).finally(() => keep(null, load));
        });
    }

    const loading = new Map();   // a load -> the media it is for, which stays while it goes on
    function keep(m, load) {
        if (m) loading.set(load, m);
        else loading.delete(load);
    }

    async function fetchTrack(t) {
        if (!t.src) return null;
        const url = M.trackUrl(t.element);
        let response = await g.fetch(url).catch(() => null);
        // A path from the root is the app's, or as in a <video>'s src the disk's.
        if (!(response && response.ok) && /^\/(?!\/)/.test(t.src)) response = await g.fetch('file://' + encodeURI(t.src));
        if (!response || !response.ok) return null;
        const text = await response.text();
        const vtt = M.vtt.parse(text);
        if (vtt) return vtt;
        const type = (response.headers && response.headers.get('content-type')) || '';
        const srt = /\.srt$/i.test(url.replace(/[?#].*$/, '')) || /subrip|\bsrt\b/i.test(type) || M.vtt.isSrt(text);
        return srt ? M.vtt.parseSrt(text) : null;
    }

    function ended(t, file) {
        t.load = null;
        t.status = file ? LOADED : FAILED;
        if (file) {
            t.styles = file.styles;
            for (const c of file.cues) {
                new VTTCue(MADE, 0, '', c);
                putCue(t, c);
            }
        }
        fire(t.element, file ? 'load' : 'error');
        touched(t);
        if (t.media) tellWaiting(t.media);
    }

    // `canplaythrough`, and what plays by itself, wait for the tracks that are wanted.
    function tellWaiting(m) {
        const waits = itemsIn(m).some((t) => t.element &&
            (m.selecting && byDefault(t) || t.mode !== 'disabled' && t.status < LOADED));
        if (waits === m.waiting) return;
        m.waiting = waits;
        M.tracksWaiting(m.element, waits);
    }

    // ---- time --------------------------------------------------------------

    function timeOf(m) {
        const { currentTime, duration, ended } = m.element;
        return ended && duration > currentTime ? duration : currentTime;
    }

    // Which cues are active now, and what they are told of it.
    function look(m) {
        const element = m.element;
        if (element.seeking) {
            m.jumped = true;   // its cues are those of where it lands
            return;
        }
        if (!m.started && (!element.paused || element.currentTime > 0)) m.started = true;
        const now = timeOf(m);
        const back = now < m.last;
        if (back && !m.jumped && element.loop) march(m, element.duration, true);   // round again
        march(m, now, !m.jumped && !back);
        m.jumped = false;
    }

    function march(m, now, natural) {
        const events = [], changed = new Set();
        let stop = false, index = 0;
        const say = (time, c, type) => events.push({ time, at: index, exit: type === 'exit' ? 1 : 0, c, type });
        for (const t of itemsIn(m)) {
            if (t.mode === 'disabled') continue;
            for (const c of sorted(t)) {
                index++;
                const active = m.started && c.start <= now && now < c.end;
                const missed = natural && m.started && !active && !c.active && c.start >= m.last && c.end <= now &&
                    !(m.counted && c.end <= m.last);
                if (active === c.active && !missed) continue;
                if (missed || active) say(c.start, c, 'enter');
                if (missed || !active) {
                    say(Math.max(c.start, c.end), c, 'exit');
                    if (natural && c.pauseOnExit) stop = true;
                }
                c.active = active;
                changed.add(t);
            }
        }
        m.last = now;
        m.counted = natural;
        if (!changed.size) return;
        if (stop && !m.element.paused) m.element.pause();
        events.sort((a, b) => a.time - b.time || a.at - b.at || a.exit - b.exit);
        for (const e of events) m.queue.push([e.c.object, e.type]);
        for (const t of changed) {
            m.queue.push([t.object, 'cuechange']);
            if (t.element) m.queue.push([t.element, 'cuechange']);
        }
        m.styledAt = 0;
        laterTell(m);
    }

    function tell(m) {
        while (m.queue.length) fire(...m.queue.shift());
    }
    function laterTell(m) {
        if (m.telling) return;
        m.telling = true;
        later(() => {
            m.telling = false;
            tell(m);
        });
    }

    // A track is not what it was: its cues are looked at, in a task.
    function touched(t) {
        if (t.media) touchedMedia(t.media);
    }
    function touchedMedia(m) {
        m.styledAt = 0;
        if (m.wanted) return;
        m.wanted = true;
        later(() => {
            m.wanted = false;
            look(m);
            tell(m);
            attend(m);
        });
    }

    // Shows what is to be shown, and says whether the element is looked at each frame.
    function attend(m) {
        const time = M.capture.now();
        const now = m.last;
        if (!m.styledAt || time - m.styledAt > RESTYLE_US || now >= m.again) {
            const some = [];
            let before = 0;   // showing tracks: each has its automatic line above the last one's
            for (const t of itemsIn(m)) {
                if (t.mode !== 'showing') continue;
                if (['subtitles', 'captions'].includes(kindOf(t))) {
                    for (const c of sorted(t)) if (c.active) some.push({ cue: c, track: t, before });
                }
                before++;
            }
            const had = m.shown;
            m.shown = some.length > 0;
            m.styledAt = time;
            if (had || m.shown) m.again = M.showCues(m.element, some, now);
        }
        const playing = !m.element.paused && !m.element.ended && itemsIn(m).some((t) => t.mode !== 'disabled');
        if (playing || (m.shown && m.element.isConnected)) awake.add(m);
        else awake.delete(m);
        eachFrame(poll, awake.size > 0);
    }

    function poll() {
        for (const m of Array.from(awake)) {
            if (!m.element.paused) look(m);
            tell(m);
            attend(m);
        }
    }

    // ---- what the elements have --------------------------------------------

    const attribute = (name) => ({
        enumerable: true,
        configurable: true,
        get() { return this.getAttribute(name) || ''; },
        set(v) { this.setAttribute(name, String(v)); },
    });

    const Track = g.HTMLTrackElement;
    const isTrack = (object) => {
        if (!(object instanceof Track)) throw new TypeError('Illegal invocation');
        return stateOf(object);
    };
    Object.defineProperties(Track.prototype, {
        kind: {
            ...attribute('kind'),
            get() { return kindOf(isTrack(this)); },
        },
        src: {
            enumerable: true,
            configurable: true,
            get() { return M.trackUrl(this); },
            set(v) {
                const t = isTrack(this);
                this.setAttribute('src', String(v));
                syncTrack(t);
            },
        },
        srclang: attribute('srclang'),
        label: attribute('label'),
        default: {
            enumerable: true,
            configurable: true,
            get() { return this.hasAttribute('default'); },
            set(v) {
                if (v) this.setAttribute('default', '');
                else this.removeAttribute('default');
            },
        },
        readyState: {
            enumerable: true,
            configurable: true,
            get() {
                const t = isTrack(this);
                syncTrack(t);
                return t.status;
            },
        },
        track: {
            enumerable: true,
            configurable: true,
            get() {
                const t = isTrack(this);
                syncTrack(t);
                return t.object;
            },
        },
    });
    const STATES = { NONE, LOADING, LOADED, ERROR: FAILED };
    for (const to of [Track, Track.prototype]) {
        for (const name of Object.keys(STATES)) {
            Object.defineProperty(to, name, { value: STATES[name], enumerable: true });
        }
    }

    const media = g.HTMLMediaElement.prototype;
    const mediaState = (object) => {
        if (!isMedia(object)) throw new TypeError('Illegal invocation');
        const m = mediaOf(object);
        syncMedia(m);
        return m;
    };
    Object.defineProperty(media, 'textTracks', {
        enumerable: true,
        configurable: true,
        get() { return mediaState(this).list; },
    });
    const methods = {
        addTextTrack(kind, label = '', language = '') {
            const m = mediaState(this);
            if (!KINDS.includes(String(kind))) throw new TypeError('addTextTrack: "' + kind + '" is not a kind of text track');
            const t = newTrack({
                kind: String(kind), label: String(label), srclang: String(language), mode: 'hidden', configured: true,
                status: LOADED,
            });
            m.added.push(t);
            syncMedia(m);
            return t.object;
        },
        removeTextTrack(track) {
            const m = mediaState(this);
            const t = tracks.get(track);
            if (!t) throw new TypeError('removeTextTrack: needs a TextTrack');
            const at = m.added.indexOf(t);
            if (at < 0) throw domError('NotFoundError', 'removeTextTrack: the track was not added to this element');
            m.added.splice(at, 1);
            syncMedia(m);
        },
    };
    for (const name of Object.keys(methods)) {
        Object.defineProperty(media, name, { value: methods[name], writable: true, enumerable: true, configurable: true });
    }
    Object.defineProperty(media.addTextTrack, 'length', { value: 1, configurable: true });

    // A <track> came, went or changed (host_text_tracks.cpp): the element is
    // the media element it is in or was in, or the <track>.
    M.tracksNoted = (element) => {
        if (isMedia(element)) syncMedia(mediaOf(element));
        else if (element instanceof Track) syncTrack(stateOf(element));
    };

    M.resetTracks = () => {
        awake.clear();
        loading.clear();
    };

    Object.assign(g, { TextTrack, TextTrackList, TextTrackCue, TextTrackCueList, VTTCue, VTTRegion });
})();
