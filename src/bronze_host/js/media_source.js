// MediaSource, SourceBuffer and SourceBufferList, and the managed ones
// (docs/media-source-api.js), over a stream a media element reads
// (host_media_source.cpp).
//
// Bytes are kept as they are appended and read in a task of their own, as on
// the web. Whether an element has the stream is asked on a timer, for as long
// as a URL names it or an element shows it, and whenever the page asks for
// something that hangs on it. It is the same on a page and in a dedicated
// Worker, whose source a page's element has by its handle.
(function () {
    'use strict';

    const g = globalThis;
    const M = g.__bro_media;
    const { domError, report, fire, tag, handler, state, made, classes } = M.shared;
    const inWorker = !g.HTMLMediaElement;
    const sources = new WeakMap(), buffers = new WeakMap(), lists = new WeakMap();
    const MADE = {};   // only this file constructs a SourceBuffer
    const LOOK_MS = 5;
    const TRIES = 50;                 // how often an element is waited for
    const LOW = 10, ENOUGH = 30;      // seconds ahead: a managed source wants more, and has enough

    function own(map, object) {
        const s = map.get(object);
        if (!s) throw new TypeError('Illegal invocation');
        return s;
    }

    const later = (object, event) => { g.setTimeout(() => fire(object, event), 0); };
    const invalid = (message) => domError('InvalidStateError', message);

    function finite(v, what) {
        const n = Number(v);
        if (!Number.isFinite(n)) throw new TypeError(what + ': not a finite number');
        return n;
    }

    // ---- types -------------------------------------------------------------

    const WITHIN = {
        webm: /^(vp8|vp08|vp9|vp09|av01|av1|opus|vorbis)(\.|$)/,
        mp4: /^(avc1|avc3|hvc1|hev1|vp09|av01|mp4a|opus|flac)(\.|$)/,
    };
    const PICTURES = /^(vp|av|hvc|hev)/;

    // The parameters of a MIME type by their names; null when it is malformed.
    function parametersOf(text) {
        const out = {};
        while (text.trim()) {
            const m = /^\s*;\s*([^\s=;"]+)\s*=\s*(?:"([^"]*)"|([^\s;"]+))/.exec(text);
            if (!m) return null;
            out[m[1]] = m[2] === undefined ? m[3] : m[2];
            text = text.slice(m[0].length);
        }
        return out;
    }

    function supports(type) {
        const m = /^\s*(video|audio)\/([a-z0-9.+-]+)\s*(;[\s\S]*)?$/.exec(type.toLowerCase());
        if (!m) return false;
        const base = m[1] + '/' + m[2], within = WITHIN[m[2]];
        if (!within) return !m[3] && M.pageStreamType(base);
        const parameters = parametersOf(m[3] || '');
        if (!parameters) return false;
        // WebM has to say what is in it.
        if (parameters.codecs === undefined) return m[2] === 'mp4' && M.pageStreamType(base);
        const names = parameters.codecs.split(',').map((name) => name.trim());
        if (!names.every((name) => within.test(name) && !(m[1] === 'audio' && PICTURES.test(name)))) return false;
        return M.pageStreamType(base + '; codecs="' + names.join(',') + '"');
    }
    // A buffer finds out by itself what nobody said.
    const takes = (type) => (/codecs/i.test(type) ? supports(type) : M.pageStreamType(type));

    // ---- lists -------------------------------------------------------------

    class SourceBufferList extends EventTarget {
        constructor(made) {
            super();
            if (made !== MADE) throw new TypeError('Illegal constructor');
            lists.set(this, { items: [], source: null });
        }
        get length() { return itemsOf(this).length; }
        [Symbol.iterator]() { return itemsOf(this)[Symbol.iterator](); }
    }
    tag(SourceBufferList, 'SourceBufferList');
    for (const type of ['addsourcebuffer', 'removesourcebuffer']) handler(SourceBufferList, type);

    function itemsOf(object) {
        const list = own(lists, object);
        if (list.source) current(list.source);
        return list.items;
    }
    function setList(object, items) {
        const list = lists.get(object);
        for (let i = items.length; i < list.items.length; i++) delete object[i];
        items.forEach((item, i) => Object.defineProperty(object, i, { value: item, enumerable: true, configurable: true }));
        list.items = items;
    }
    function takeFrom(object, buffer) {
        const { items } = lists.get(object);
        if (!items.includes(buffer)) return;
        setList(object, items.filter((b) => b !== buffer));
        later(object, 'removesourcebuffer');
    }
    function empty(object) {
        if (!lists.get(object).items.length) return;
        setList(object, []);
        later(object, 'removesourcebuffer');
    }
    const allOf = (s) => lists.get(s.all).items;

    // ---- the tracks (media_tracks.js) ----------------------------------------

    const { makeTracks, makeTrackGroup, setTracks, dropTracks, chosen } = M.shared;
    const bySrc = new Map();   // what an element may have as its currentSrc -> the source, until it closes

    const tracksOf = (s) => allOf(s).flatMap((buffer) => buffers.get(buffer).tracks);
    M.shared.sourceTracks = (element) => {
        const s = bySrc.get(M.shared.givenUrl(element) || element.currentSrc);
        return s ? tracksOf(s) : null;
    };

    // A buffer has had its init segment. The first of a kind anywhere is what plays.
    function describe(b) {
        const s = b.source, seen = new Set(tracksOf(s).map((t) => t.picture));
        const infos = s.stream.tracks(b.id);
        for (const info of infos) {
            info.first = !seen.has(info.picture);
            seen.add(info.picture);
        }
        b.tracks = makeTracks(infos, b.object, () => tracksOf(s));
        b.group.sync();
        // The element would take the first in the order of the buffers.
        const all = tracksOf(s);
        if (all.some((t) => !t.on)) s.stream.choose(...chosen(all));
        noteActive(s);
    }

    // The page turned a track of it on or off.
    function turned(b) {
        const s = b.source;
        if (!s) return;
        s.stream.choose(...chosen(tracksOf(s)));
        noteActive(s);
    }

    // The active buffers are those with a track that plays.
    function noteActive(s) {
        const before = lists.get(s.active).items;
        const now = allOf(s).filter((buffer) => buffers.get(buffer).tracks.some((t) => t.on));
        setList(s.active, now);
        if (now.some((buffer) => !before.includes(buffer))) later(s.active, 'addsourcebuffer');
        if (before.some((buffer) => !now.includes(buffer))) later(s.active, 'removesourcebuffer');
    }

    // Takes a removed buffer's tracks from it.
    function takeTracks(b) {
        const gone = b.tracks;
        b.tracks = [];
        return gone;
    }

    // ---- stretches of time ---------------------------------------------------

    function pairsOf(ranges) {
        const out = [];
        for (let i = 0; i < ranges.length; i++) out.push([ranges.start(i), ranges.end(i)]);
        return out;
    }
    // What of `a` is not in `b`, both in order.
    function less(a, b) {
        const out = [];
        for (let [start, end] of a) {
            for (const [from, until] of b) {
                if (until <= start || from >= end) continue;
                if (from > start) out.push([start, from]);
                start = until;
            }
            if (start < end) out.push([start, end]);
        }
        return out;
    }
    const timeRanges = (pairs) => M.timeRanges(...pairs.flat());

    class BufferedChangeEvent extends Event {
        constructor(type, init) {
            super(type, init);
            for (const name of ['addedRanges', 'removedRanges']) {
                const given = init ? init[name] : undefined;
                if (given !== undefined && !(given instanceof g.TimeRanges)) throw new TypeError('BufferedChangeEvent: `' + name + '` is a TimeRanges');
                Object.defineProperty(this, name, { value: given || timeRanges([]), enumerable: true });
            }
        }
    }
    tag(BufferedChangeEvent, 'BufferedChangeEvent');

    // Tells the page of a managed buffer what came and went since it was last told.
    function noteBuffered(b) {
        if (!b.managed || !b.source) return;
        const before = b.told, now = pairsOf(b.source.stream.buffered(b.id));
        b.told = now;
        const added = less(now, before), removed = less(before, now);
        if (!added.length && !removed.length) return;
        later(b.object, new BufferedChangeEvent('bufferedchange', { addedRanges: timeRanges(added), removedRanges: timeRanges(removed) }));
    }

    // ---- a buffer ----------------------------------------------------------

    function bufferOf(object) {
        const b = own(buffers, object);
        if (b.source) current(b.source);
        return b;
    }

    // What may be done to it: it is still there, and nothing is under way.
    function idle(object, what) {
        const b = bufferOf(object);
        if (!b.source) throw invalid('SourceBuffer.' + what + ': the buffer was removed');
        if (b.job) throw invalid('SourceBuffer.' + what + ': the buffer is updating');
        return b;
    }

    // An ended source goes on with what is changed now.
    function goOn(source) {
        if (source.state !== 'ended') return;
        source.state = 'open';
        source.stream.reopen();
        later(source.object, 'sourceopen');
    }

    // `work(done, going)` is done in a task of its own, between updatestart and
    // updateend. It calls done with whether all went well, unless `going` says
    // that the page has called it off.
    function begin(b, kind, work) {
        const job = { kind };
        const going = () => b.job === job;
        const done = (good) => {
            if (!going()) return;
            b.job = null;
            if (!good && b.source.state === 'open') endWith(b.source, 'decode');
            noteBuffered(b);
            fire(b.object, good ? 'update' : 'error');
            fire(b.object, 'updateend');
        };
        b.job = job;
        later(b.object, 'updatestart');
        g.setTimeout(() => {
            if (!going()) return;
            try {
                work(done, going);
            } catch (e) {
                report(e);
                done(false);
            }
        }, 0);
    }

    function stopJob(b) {
        if (!b.job) return;
        b.job = null;
        later(b.object, 'abort');
        later(b.object, 'updateend');
    }

    // Bytes as the stream takes them; null for none.
    function bytesOf(data) {
        const view = ArrayBuffer.isView(data);
        if (Object.prototype.toString.call(view ? data.buffer : data) !== '[object ArrayBuffer]') {
            throw new TypeError('SourceBuffer.appendBuffer: needs an ArrayBuffer or a view of one, not shared');
        }
        if (!data.byteLength) return null;
        return view ? new Uint8Array(data.buffer, data.byteOffset, data.byteLength) : data;
    }

    // Reads what was offered. When that was the last the element waited for, it
    // hears of its tracks before the page hears that all is read.
    function read(b, done, going) {
        const s = b.source, { stream } = s;
        const wrong = stream.append(b.id);
        if (wrong) {
            console.error('SourceBuffer.appendBuffer: ' + wrong);
            return done(false);
        }
        if (!b.tracks.length && stream.described(b.id)) describe(b);
        let tries = 0;
        const wait = () => {
            if (!going()) return;
            noteTold(s);
            if (!stream.known() || s.told || ++tries > TRIES) done(true);
            else g.setTimeout(wait, LOOK_MS);
        };
        wait();
    }

    class SourceBuffer extends EventTarget {
        constructor(made, source, id) {
            super();
            if (made !== MADE) throw new TypeError('Illegal constructor');
            const b = { object: this, source, id, job: null, timeless: false, managed: false, told: [], tracks: [], group: null };
            b.group = makeTrackGroup(() => setTracks(b.group, b.tracks, false), () => turned(b));
            buffers.set(this, b);
        }

        get audioTracks() { return bufferOf(this).group.audio; }
        get videoTracks() { return bufferOf(this).group.video; }

        get updating() { return !!bufferOf(this).job; }

        get buffered() {
            const b = bufferOf(this);
            if (!b.source) throw invalid('SourceBuffer.buffered: the buffer was removed');
            return b.source.stream.buffered(b.id);
        }

        get mode() {
            const b = bufferOf(this);
            return b.source && b.source.stream.rule(b.id, 'sequence') ? 'sequence' : 'segments';
        }
        set mode(v) {
            const mode = String(v);
            if (mode !== 'segments' && mode !== 'sequence') return;
            const b = idle(this, 'mode');
            if (b.timeless && mode === 'segments') throw new TypeError('SourceBuffer.mode: what is appended says no times to go by');
            goOn(b.source);
            if (b.source.stream.midway(b.id)) throw invalid('SourceBuffer.mode: a segment is half there');
            b.source.stream.setRule(b.id, 'sequence', mode === 'sequence');
        }

        get timestampOffset() {
            const b = bufferOf(this);
            return b.source ? b.source.stream.rule(b.id, 'offset') : 0;
        }
        set timestampOffset(v) {
            const offset = finite(v, 'SourceBuffer.timestampOffset');
            const b = idle(this, 'timestampOffset');
            goOn(b.source);
            if (b.source.stream.midway(b.id)) throw invalid('SourceBuffer.timestampOffset: a segment is half there');
            b.source.stream.setRule(b.id, 'offset', offset);
        }

        get appendWindowStart() {
            const b = bufferOf(this);
            return b.source ? b.source.stream.rule(b.id, 'from') : 0;
        }
        set appendWindowStart(v) {
            const from = finite(v, 'SourceBuffer.appendWindowStart');
            const b = idle(this, 'appendWindowStart');
            if (from < 0 || from >= this.appendWindowEnd) throw new TypeError('SourceBuffer.appendWindowStart: not within 0 and appendWindowEnd');
            b.source.stream.setRule(b.id, 'from', from);
        }

        get appendWindowEnd() {
            const b = bufferOf(this);
            return b.source ? b.source.stream.rule(b.id, 'until') : Infinity;
        }
        set appendWindowEnd(v) {
            const until = Number(v);
            const b = idle(this, 'appendWindowEnd');
            if (!(until > this.appendWindowStart)) throw new TypeError('SourceBuffer.appendWindowEnd: not after appendWindowStart');
            b.source.stream.setRule(b.id, 'until', until);
        }

        appendBuffer(data) {
            const bytes = bytesOf(data);
            const b = idle(this, 'appendBuffer');
            const source = b.source;
            if (source.failed) throw invalid('SourceBuffer.appendBuffer: the media element has failed');
            goOn(source);
            if (bytes && !source.stream.offer(b.id, bytes)) {
                throw domError('QuotaExceededError', 'SourceBuffer.appendBuffer: the buffer is full; remove() makes room');
            }
            begin(b, 'append', (done, going) => read(b, done, going));
        }

        abort() {
            const b = bufferOf(this);
            if (!b.source) throw invalid('SourceBuffer.abort: the buffer was removed');
            if (b.source.state !== 'open') throw invalid('SourceBuffer.abort: the media source is not open');
            if (b.job && b.job.kind === 'remove') throw invalid('SourceBuffer.abort: the buffer is removing');
            stopJob(b);
            const { stream } = b.source;
            stream.reset(b.id);
            stream.setRule(b.id, 'from', 0);
            stream.setRule(b.id, 'until', Infinity);
            noteBuffered(b);
        }

        remove(start, end) {
            const from = finite(start, 'SourceBuffer.remove'), until = Number(end);
            const b = idle(this, 'remove');
            const { stream } = b.source;
            const length = stream.duration();
            if (Number.isNaN(length) || from < 0 || from > length) throw new TypeError('SourceBuffer.remove: `start` is not within the duration');
            if (!(until > from)) throw new TypeError('SourceBuffer.remove: `end` is not after `start`');
            goOn(b.source);
            begin(b, 'remove', (done) => {
                stream.remove(b.id, from, until);
                done(true);
            });
        }

        changeType(type) {
            const name = String(type);
            if (!name) throw new TypeError('SourceBuffer.changeType: needs a type');
            const b = idle(this, 'changeType');
            if (!takes(name)) throw domError('NotSupportedError', "SourceBuffer.changeType: '" + name + "' is not supported");
            goOn(b.source);
            b.source.stream.reset(b.id);
            b.source.stream.changeType(b.id, name);
            setTimeless(b, name);
        }
    }
    tag(SourceBuffer, 'SourceBuffer');
    for (const type of ['updatestart', 'update', 'updateend', 'error', 'abort']) handler(SourceBuffer, type);

    function setTimeless(b, type) {
        b.timeless = M.pageStreamTimeless(type);
        if (b.timeless) b.source.stream.setRule(b.id, 'sequence', true);
    }

    class ManagedSourceBuffer extends SourceBuffer {
        constructor(made, source, id) {
            super(made, source, id);
            buffers.get(this).managed = true;
        }
    }
    tag(ManagedSourceBuffer, 'ManagedSourceBuffer');
    handler(ManagedSourceBuffer, 'bufferedchange');

    // ---- the source --------------------------------------------------------

    const looked = new Set();   // the sources whose element is asked after
    let timer = 0;

    function look() {
        timer = 0;
        for (const s of Array.from(looked)) {
            const { stream } = s;
            if (s.state !== 'closed') {
                current(s);
                if (s.state !== 'closed') {
                    noteTold(s);
                    if (s.managed) stir(s);
                }
            } else if (stream.attached() && stream.attachments() !== s.seen) {
                s.seen = stream.attachments();
                s.state = 'open';
                fire(s.object, 'sourceopen');
            } else if (!stream.attached() && !s.urls.size && (!s.handle || s.seen)) {
                looked.delete(s);
            }
        }
        arm();
    }
    function arm() {
        if (!timer && looked.size) timer = g.setTimeout(look, LOOK_MS);
    }

    // The source as it is now: closed when its element has let go of it, or
    // failed before it had any tracks.
    function current(s) {
        if (s.state === 'closed') return s;
        const { stream } = s;
        if (!stream.attached() || stream.attachments() !== s.seen || (s.failed && !s.told && stream.failureTold())) close(s);
        return s;
    }

    // Whether the element has heard of its tracks: it has looked since they were there.
    function noteTold(s) {
        if (s.told || s.failed || !s.stream.known()) return;
        const looks = s.stream.looks();
        if (s.knownAt < 0) s.knownAt = looks;
        else if (looks > s.knownAt) s.told = true;
    }

    // Whether a managed source wants more.
    function stir(s) {
        const wants = !s.failed && s.stream.ahead() < (s.streaming ? ENOUGH : LOW);
        if (wants === s.streaming) return;
        s.streaming = wants;
        fire(s.object, wants ? 'startstreaming' : 'endstreaming');
    }

    function close(s) {
        s.state = 'closed';
        s.failed = s.told = false;
        s.knownAt = -1;
        if (s.streaming) {
            s.streaming = false;
            later(s.object, 'endstreaming');
        }
        const gone = [];
        for (const buffer of allOf(s)) {
            const b = buffers.get(buffer);
            stopJob(b);
            b.source = null;
            s.stream.drop(b.id);
            gone.push(...takeTracks(b));
        }
        empty(s.active);
        empty(s.all);
        for (const [url, source] of Array.from(bySrc)) if (source === s && !s.urls.has(url)) bySrc.delete(url);
        dropTracks(gone);
        s.stream.clear();
        later(s.object, 'sourceclose');
    }

    const busy = (s) => allOf(s).some((buffer) => buffers.get(buffer).job);

    function endWith(s, error) {
        noteTold(s);
        s.state = 'ended';
        later(s.object, 'sourceended');
        if (!error) {
            s.stream.end();
            for (const buffer of allOf(s)) noteBuffered(buffers.get(buffer));
            return;
        }
        s.failed = true;
        s.stream.fail(error === 'network' ? 2 : 3);
    }

    class MediaSource extends EventTarget {
        constructor() {
            super();
            const s = {
                object: this, state: 'closed', failed: false, stream: null, urls: new Set(),
                all: new SourceBufferList(MADE), active: new SourceBufferList(MADE),
                seen: 0,                      // which of the stream's attachments it is open for
                told: false, knownAt: -1,     // the element has heard of its tracks
                managed: false, streaming: false,
                given: '',                    // what srcObject finds it by
                handle: null,                 // in a worker, once the page asked for it
            };
            lists.get(s.all).source = lists.get(s.active).source = s;
            sources.set(this, s);
        }

        get readyState() { return current(own(sources, this)).state; }
        get sourceBuffers() { return own(sources, this).all; }
        get activeSourceBuffers() { return own(sources, this).active; }

        get duration() {
            const s = current(own(sources, this));
            return s.state === 'closed' ? NaN : s.stream.duration();
        }
        set duration(v) {
            const length = Number(v);
            if (!(length >= 0)) throw new TypeError('MediaSource.duration: needs a number from 0 on');
            const s = current(own(sources, this));
            if (s.state !== 'open') throw invalid('MediaSource.duration: the media source is not open');
            if (busy(s)) throw invalid('MediaSource.duration: a buffer is updating');
            if (length < s.stream.latest()) throw invalid('MediaSource.duration: there are frames after that; remove() them first');
            s.stream.setDuration(Math.max(length, s.stream.highest()));
        }

        addSourceBuffer(type) {
            const s = current(own(sources, this));
            const name = String(type);
            if (!name) throw new TypeError('MediaSource.addSourceBuffer: needs a type');
            if (!takes(name)) throw domError('NotSupportedError', "MediaSource.addSourceBuffer: '" + name + "' is not supported");
            if (s.state !== 'open') throw invalid('MediaSource.addSourceBuffer: the media source is not open');
            if (s.stream.known()) throw domError('QuotaExceededError', 'MediaSource.addSourceBuffer: the element has its tracks by now');
            const Kind = s.managed ? ManagedSourceBuffer : SourceBuffer;
            const buffer = new Kind(MADE, s, s.stream.add(name));
            setTimeless(buffers.get(buffer), name);
            setList(s.all, allOf(s).concat([buffer]));
            later(s.all, 'addsourcebuffer');
            return buffer;
        }

        removeSourceBuffer(buffer) {
            const s = current(own(sources, this));
            const b = buffers.get(buffer);
            if (!b) throw new TypeError('MediaSource.removeSourceBuffer: needs a SourceBuffer');
            if (b.source !== s) throw domError('NotFoundError', 'MediaSource.removeSourceBuffer: not one of its buffers');
            stopJob(b);
            b.source = null;
            s.stream.drop(b.id);
            takeFrom(s.active, buffer);
            takeFrom(s.all, buffer);
            dropTracks(takeTracks(b));
        }

        endOfStream(error) {
            const s = current(own(sources, this));
            const why = error === undefined ? '' : String(error);
            if (error !== undefined && why !== 'network' && why !== 'decode') {
                throw new TypeError("MediaSource.endOfStream: the error is 'network' or 'decode'");
            }
            if (s.state !== 'open') throw invalid('MediaSource.endOfStream: the media source is not open');
            if (busy(s)) throw invalid('MediaSource.endOfStream: a buffer is updating');
            endWith(s, why);
        }

        setLiveSeekableRange(start, end) {
            const from = finite(start, 'MediaSource.setLiveSeekableRange'), until = finite(end, 'MediaSource.setLiveSeekableRange');
            const s = current(own(sources, this));
            if (s.state !== 'open') throw invalid('MediaSource.setLiveSeekableRange: the media source is not open');
            if (from < 0 || from > until) throw new TypeError('MediaSource.setLiveSeekableRange: needs a start from 0 on and an end no earlier');
            s.stream.setLive(from, until);
        }

        clearLiveSeekableRange() {
            const s = current(own(sources, this));
            if (s.state !== 'open') throw invalid('MediaSource.clearLiveSeekableRange: the media source is not open');
            s.stream.setLive(0, 0);
        }

        static isTypeSupported(type) { return supports(String(type)); }
        static get canConstructInDedicatedWorker() { return true; }
    }
    tag(MediaSource, 'MediaSource');
    for (const type of ['sourceopen', 'sourceended', 'sourceclose']) handler(MediaSource, type);

    class ManagedMediaSource extends MediaSource {
        constructor() {
            super();
            sources.get(this).managed = true;
        }
        get streaming() { return current(own(sources, this)).streaming; }
    }
    tag(ManagedMediaSource, 'ManagedMediaSource');
    for (const type of ['startstreaming', 'endstreaming']) handler(ManagedMediaSource, type);

    // ---- its URL -----------------------------------------------------------

    const byUrl = new Map();
    const makeUrl = g.URL.createObjectURL, dropUrl = g.URL.revokeObjectURL;
    const freshUrl = () => 'blob:null/' + g.crypto.randomUUID();

    // An element finds its stream by that URL from here on, and is waited for.
    function nameIt(s, url) {
        if (s.stream) M.pageStreamName(s.stream, url);
        else s.stream = M.pageStream(url);
        bySrc.set(url, s);
        looked.add(s);
        arm();
        return url;
    }

    g.URL.createObjectURL = function createObjectURL(object) {
        const s = sources.get(object);
        if (!s) return makeUrl.call(g.URL, object);
        const url = freshUrl();
        if (inWorker) return url;   // a worker's source is had by its handle alone
        s.urls.add(url);
        byUrl.set(url, s);
        return nameIt(s, url);
    };
    g.URL.revokeObjectURL = function revokeObjectURL(url) {
        const s = byUrl.get(String(url));
        if (!s) return dropUrl.call(g.URL, url);
        byUrl.delete(String(url));
        s.urls.delete(String(url));
        if (!s.stream.attached()) bySrc.delete(String(url));
        M.pageStreamRevoke(String(url));
    };

    // ---- srcObject, and a worker's handle ------------------------------------
    //
    // The source in a worker and the element on the page have one stream, which
    // the handle names. It is posted once at most, and not after an element had it.

    class MediaSourceHandle {
        constructor() { throw new TypeError('Illegal constructor'); }
    }
    tag(MediaSourceHandle, 'MediaSourceHandle');
    classes.MediaSourceHandle = MediaSourceHandle;   // (webcodecs_data.js packs and unpacks it)

    if (inWorker) {
        Object.defineProperty(MediaSource.prototype, 'handle', {
            enumerable: true,
            configurable: true,
            get() {
                const s = own(sources, this);
                if (!s.handle) s.handle = made(MediaSourceHandle, { moves: true, url: nameIt(s, freshUrl()), detached: false, used: false });
                return s.handle;
            },
        });
    }

    const handleOf = (object) => (object instanceof MediaSourceHandle ? state.get(object) : undefined);

    // For postMessage (host_worker_msg.cpp): whether it is one, which may be posted.
    M.checkHandle = (object) => {
        const h = handleOf(object);
        if (!h) return false;
        if (h.detached) throw domError('DataCloneError', 'MediaSourceHandle: it was transferred before');
        if (h.used) throw domError('DataCloneError', 'MediaSourceHandle: an element has had it as its srcObject');
        return true;
    };
    M.detachHandle = (object) => { handleOf(object).detached = true; };

    // And for structuredClone.
    if (g.__brokitPlatformObjects) {
        const refuse = () => { throw domError('DataCloneError', 'MediaSourceHandle: it has to be transferred'); };
        g.__brokitPlatformObjects.register({
            name: 'MediaSourceHandle', prototype: MediaSourceHandle.prototype, is: (v) => v instanceof MediaSourceHandle, write: refuse, read: refuse,
        });
    }
    const streams = g.__brokit_web && g.__brokit_web.streams;
    if (streams && typeof streams.transferOf === 'function') {
        const before = streams.transferOf;
        streams.transferOf = (v) => {
            if (!M.checkHandle(v)) return before(v);
            return { clone: made(MediaSourceHandle, Object.assign({}, state.get(v))), commit() { M.detachHandle(v); } };
        };
    }

    // For srcObject (media_play.js): the URL an element finds it by, null when it is neither.
    M.shared.sourceUrl = (object) => {
        const s = sources.get(object);
        if (s) return nameIt(s, s.given || (s.given = freshUrl()));
        const h = handleOf(object);
        if (!h) return null;
        h.used = true;
        return h.detached ? freshUrl() : h.url;
    };

    M.resetMediaSource = () => {
        looked.clear();
        byUrl.clear();
        bySrc.clear();
        timer = 0;
    };

    Object.assign(g, {
        MediaSource, MediaSourceHandle, SourceBuffer, SourceBufferList, ManagedMediaSource, ManagedSourceBuffer, BufferedChangeEvent,
    });
})();
