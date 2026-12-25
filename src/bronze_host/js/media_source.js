// MediaSource, SourceBuffer and SourceBufferList (docs/media-source-api.js)
// over a stream a media element reads (host_media_source.cpp).
//
// Bytes are read as they are appended; what a page is told of it comes in a
// task afterwards, as on the web. Whether an element has the stream is asked
// on a timer, for as long as a URL names it or an element shows it.
(function () {
    'use strict';

    const g = globalThis;
    const M = g.__bro_media;
    const { domError, report, missing, tag, handler } = M.shared;
    const sources = new WeakMap(), buffers = new WeakMap(), lists = new WeakMap();
    const MADE = {};   // only this file constructs a SourceBuffer
    const LOOK_MS = 5;

    function own(map, object) {
        const s = map.get(object);
        if (!s) throw new TypeError('Illegal invocation');
        return s;
    }

    function fire(object, type) {
        try { object.dispatchEvent(new Event(type)); } catch (e) { report(e); }
    }
    const later = (object, type) => { g.setTimeout(() => fire(object, type), 0); };
    const invalid = (message) => domError('InvalidStateError', message);

    // ---- lists -------------------------------------------------------------

    class SourceBufferList extends EventTarget {
        constructor(made) {
            super();
            if (made !== MADE) throw new TypeError('Illegal constructor');
            lists.set(this, []);
        }
        get length() { return own(lists, this).length; }
        [Symbol.iterator]() { return own(lists, this)[Symbol.iterator](); }
    }
    tag(SourceBufferList, 'SourceBufferList');
    for (const type of ['addsourcebuffer', 'removesourcebuffer']) handler(SourceBufferList, type);

    function setList(list, items) {
        const old = lists.get(list);
        for (let i = items.length; i < old.length; i++) delete list[i];
        items.forEach((item, i) => Object.defineProperty(list, i, { value: item, enumerable: true, configurable: true }));
        lists.set(list, items);
    }
    function addTo(list, buffer) {
        const items = lists.get(list);
        if (items.includes(buffer)) return;
        setList(list, items.concat([buffer]));
        later(list, 'addsourcebuffer');
    }
    function takeFrom(list, buffer) {
        const items = lists.get(list);
        if (!items.includes(buffer)) return;
        setList(list, items.filter((b) => b !== buffer));
        later(list, 'removesourcebuffer');
    }

    // ---- a buffer ----------------------------------------------------------

    // What may be done to it: it is still there, and nothing is under way.
    function idle(object, what) {
        const b = own(buffers, object);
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

    // `work` is done in a task of its own, between updatestart and updateend.
    // It answers whether all went well.
    function begin(b, kind, work) {
        const job = { kind };
        b.job = job;
        g.setTimeout(() => {
            if (b.job !== job) return;
            fire(b.object, 'updatestart');
            if (b.job !== job) return;
            let good = false;
            try { good = work(); } catch (e) { report(e); }
            b.job = null;
            fire(b.object, good ? 'update' : 'error');
            fire(b.object, 'updateend');
            if (!good && b.source && b.source.state === 'open') endWith(b.source, 'decode');
        }, 0);
    }

    function seconds(v, what) {
        const n = Number(v);
        if (!Number.isFinite(n)) throw new TypeError('SourceBuffer.' + what + ': not a finite number');
        return n;
    }

    class SourceBuffer extends EventTarget {
        constructor(made, source, id) {
            super();
            if (made !== MADE) throw new TypeError('Illegal constructor');
            buffers.set(this, { object: this, source, id, job: null });
        }

        get updating() { return !!own(buffers, this).job; }

        get buffered() {
            const b = own(buffers, this);
            if (!b.source) throw invalid('SourceBuffer.buffered: the buffer was removed');
            return b.source.stream.buffered(b.id);
        }

        get mode() {
            const b = own(buffers, this);
            return b.source && b.source.stream.rule(b.id, 'sequence') ? 'sequence' : 'segments';
        }
        set mode(v) {
            const mode = String(v);
            if (mode !== 'segments' && mode !== 'sequence') return;
            const b = idle(this, 'mode');
            goOn(b.source);
            b.source.stream.setRule(b.id, 'sequence', mode === 'sequence');
        }

        get timestampOffset() {
            const b = own(buffers, this);
            return b.source ? b.source.stream.rule(b.id, 'offset') : 0;
        }
        set timestampOffset(v) {
            const offset = seconds(v, 'timestampOffset');
            const b = idle(this, 'timestampOffset');
            goOn(b.source);
            b.source.stream.setRule(b.id, 'offset', offset);
        }

        get appendWindowStart() {
            const b = own(buffers, this);
            return b.source ? b.source.stream.rule(b.id, 'from') : 0;
        }
        set appendWindowStart(v) {
            const from = seconds(v, 'appendWindowStart');
            const b = idle(this, 'appendWindowStart');
            if (from < 0 || from >= this.appendWindowEnd) throw new TypeError('SourceBuffer.appendWindowStart: not within 0 and appendWindowEnd');
            b.source.stream.setRule(b.id, 'from', from);
        }

        get appendWindowEnd() {
            const b = own(buffers, this);
            return b.source ? b.source.stream.rule(b.id, 'until') : Infinity;
        }
        set appendWindowEnd(v) {
            const until = Number(v);
            const b = idle(this, 'appendWindowEnd');
            if (!(until > this.appendWindowStart)) throw new TypeError('SourceBuffer.appendWindowEnd: not after appendWindowStart');
            b.source.stream.setRule(b.id, 'until', until);
        }

        appendBuffer(data) {
            const b = idle(this, 'appendBuffer');
            const source = b.source;
            if (source.failed) throw invalid('SourceBuffer.appendBuffer: the media element has failed');
            goOn(source);
            const before = source.stream.described(b.id);
            const wrong = source.stream.append(b.id, data);
            if (wrong === 'full') throw domError('QuotaExceededError', 'SourceBuffer.appendBuffer: the buffer is full; remove() makes room');
            if (!before && source.stream.described(b.id)) addTo(source.active, this);
            begin(b, 'append', () => {
                if (wrong) console.error('SourceBuffer.appendBuffer: ' + wrong);
                return !wrong;
            });
        }

        abort() {
            const b = own(buffers, this);
            if (!b.source) throw invalid('SourceBuffer.abort: the buffer was removed');
            if (b.source.state !== 'open') throw invalid('SourceBuffer.abort: the media source is not open');
            if (b.job && b.job.kind === 'remove') throw invalid('SourceBuffer.abort: the buffer is removing');
            stopJob(b);
            const { stream } = b.source;
            stream.reset(b.id);
            stream.setRule(b.id, 'from', 0);
            stream.setRule(b.id, 'until', Infinity);
        }

        remove(start, end) {
            const from = seconds(start, 'remove'), until = Number(end);
            const b = idle(this, 'remove');
            const length = b.source.stream.duration();
            if (Number.isNaN(length) || from < 0 || from > length) throw new TypeError('SourceBuffer.remove: `start` is not within the duration');
            if (!(until > from)) throw new TypeError('SourceBuffer.remove: `end` is not after `start`');
            goOn(b.source);
            const { stream } = b.source;
            begin(b, 'remove', () => {
                stream.remove(b.id, from, until);
                return true;
            });
        }

        changeType(type) {
            const name = String(type);
            if (!name) throw new TypeError('SourceBuffer.changeType: needs a type');
            const b = idle(this, 'changeType');
            if (!M.pageStreamType(name)) throw domError('NotSupportedError', "SourceBuffer.changeType: '" + name + "' is not supported");
            goOn(b.source);
            b.source.stream.reset(b.id);
            b.source.stream.changeType(b.id, name);
        }
    }
    tag(SourceBuffer, 'SourceBuffer');
    for (const type of ['updatestart', 'update', 'updateend', 'error', 'abort']) handler(SourceBuffer, type);

    function stopJob(b) {
        if (!b.job) return;
        b.job = null;
        later(b.object, 'abort');
        later(b.object, 'updateend');
    }

    // ---- the source --------------------------------------------------------

    const looked = new Set();   // the sources whose element is asked after
    let timer = 0;

    function look() {
        timer = 0;
        for (const s of Array.from(looked)) {
            const attached = s.stream.attached();
            if (attached && s.state === 'closed') {
                s.state = 'open';
                fire(s.object, 'sourceopen');
            } else if (!attached && s.state !== 'closed') {
                close(s);
            } else if (!attached && !s.urls.size) {
                looked.delete(s);
            }
        }
        arm();
    }
    function arm() {
        if (!timer && looked.size) timer = g.setTimeout(look, LOOK_MS);
    }

    // The element has let go of it.
    function close(s) {
        s.state = 'closed';
        s.failed = false;
        for (const buffer of lists.get(s.all).slice()) dropBuffer(s, buffer);
        s.stream.clear();
        fire(s.object, 'sourceclose');
    }

    function dropBuffer(s, buffer) {
        const b = buffers.get(buffer);
        stopJob(b);
        b.source = null;
        s.stream.drop(b.id);
        takeFrom(s.active, buffer);
        takeFrom(s.all, buffer);
    }

    const busy = (s) => lists.get(s.all).some((buffer) => buffers.get(buffer).job);

    function endWith(s, error) {
        s.state = 'ended';
        later(s.object, 'sourceended');
        if (!error) return s.stream.end();
        s.failed = true;
        s.stream.fail(error === 'network' ? 2 : 3);
    }

    class MediaSource extends EventTarget {
        constructor() {
            super();
            sources.set(this, {
                object: this, state: 'closed', failed: false, stream: null, urls: new Set(),
                all: new SourceBufferList(MADE), active: new SourceBufferList(MADE),
            });
        }

        get readyState() { return own(sources, this).state; }
        get sourceBuffers() { return own(sources, this).all; }
        get activeSourceBuffers() { return own(sources, this).active; }

        get duration() {
            const s = own(sources, this);
            return s.state === 'closed' ? NaN : s.stream.duration();
        }
        set duration(v) {
            const length = Number(v);
            if (!(length >= 0)) throw new TypeError('MediaSource.duration: needs a number from 0 on');
            const s = own(sources, this);
            if (s.state !== 'open') throw invalid('MediaSource.duration: the media source is not open');
            if (busy(s)) throw invalid('MediaSource.duration: a buffer is updating');
            if (length < s.stream.latest()) throw invalid('MediaSource.duration: there are frames after that; remove() them first');
            s.stream.setDuration(Math.max(length, s.stream.highest()));
        }

        addSourceBuffer(type) {
            const s = own(sources, this);
            const name = String(type);
            if (!name) throw new TypeError('MediaSource.addSourceBuffer: needs a type');
            if (!M.pageStreamType(name)) throw domError('NotSupportedError', "MediaSource.addSourceBuffer: '" + name + "' is not supported");
            if (s.state !== 'open') throw invalid('MediaSource.addSourceBuffer: the media source is not open');
            if (s.stream.known()) throw domError('QuotaExceededError', 'MediaSource.addSourceBuffer: the element has its tracks by now');
            const buffer = new SourceBuffer(MADE, s, s.stream.add(name));
            addTo(s.all, buffer);
            return buffer;
        }

        removeSourceBuffer(buffer) {
            const s = own(sources, this);
            if (!lists.get(s.all).includes(buffer)) throw domError('NotFoundError', 'MediaSource.removeSourceBuffer: not one of its buffers');
            dropBuffer(s, buffer);
        }

        endOfStream(error) {
            const s = own(sources, this);
            if (!missing(error) && error !== 'network' && error !== 'decode') {
                throw new TypeError("MediaSource.endOfStream: the error is 'network' or 'decode'");
            }
            if (s.state !== 'open') throw invalid('MediaSource.endOfStream: the media source is not open');
            if (busy(s)) throw invalid('MediaSource.endOfStream: a buffer is updating');
            endWith(s, error);
        }

        static isTypeSupported(type) {
            const name = String(type);
            return name !== '' && M.pageStreamType(name);
        }
        static get canConstructInDedicatedWorker() { return false; }
    }
    tag(MediaSource, 'MediaSource');
    for (const type of ['sourceopen', 'sourceended', 'sourceclose']) handler(MediaSource, type);

    // ---- its URL -----------------------------------------------------------

    const byUrl = new Map();
    const makeUrl = g.URL.createObjectURL, dropUrl = g.URL.revokeObjectURL;

    g.URL.createObjectURL = function createObjectURL(object) {
        const s = sources.get(object);
        if (!s) return makeUrl.call(g.URL, object);
        // Every URL of a source is of the one stream.
        for (const url of s.urls) return url;
        const url = 'blob:null/' + g.crypto.randomUUID();
        if (s.stream) M.pageStreamName(s.stream, url);
        else s.stream = M.pageStream(url);
        s.urls.add(url);
        byUrl.set(url, s);
        looked.add(s);
        arm();
        return url;
    };
    g.URL.revokeObjectURL = function revokeObjectURL(url) {
        const s = byUrl.get(String(url));
        if (!s) return dropUrl.call(g.URL, url);
        byUrl.delete(String(url));
        s.urls.delete(String(url));
        M.pageStreamRevoke(String(url));
    };

    M.resetMediaSource = () => {
        looked.clear();
        byUrl.clear();
        timer = 0;
    };

    Object.assign(g, { MediaSource, SourceBuffer, SourceBufferList });
})();
