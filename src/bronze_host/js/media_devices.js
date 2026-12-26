// navigator.mediaDevices, the microphones of getUserMedia, and setSinkId of
// audio contexts and media elements (docs/media-devices-api.js), over the
// hooks of host_media_devices.cpp.
//
// A microphone is a Source of media_capture.js with a device of its own: open
// while one of its tracks is live, taken from or not, and let go with the last.
// It feeds what plays it (attach) and what sends it (send) from its own thread;
// who takes samples has them once a frame.
(function () {
    'use strict';

    const g = globalThis;
    const M = g.__bro_media;
    const nav = g.navigator;
    if (!nav || !M || !M.devices) return;
    const { domError, report, missing, tag, handler } = M.shared;
    const { Source, MediaStreamTrack, makeTrack, mute, streamClass } = M.capture;

    const POLL_MS = 500;        // how often the devices are looked at, while somebody wants to know
    const OPEN_MS = 4000;       // a device that has not opened by then does not
    const LEVEL_MS = 2000;      // a level nobody asks for any more is not listened for

    const wait = (ms) => new Promise((resolve) => { g.setTimeout(resolve, ms); });
    const named = (id) => (missing(id) || id === 'default' ? '' : String(id));

    class OverconstrainedError extends g.DOMException {
        constructor(constraint, message) {
            super(missing(message) ? '' : String(message), 'OverconstrainedError');
            Object.defineProperty(this, 'constraint', { value: String(constraint), enumerable: true, configurable: true });
        }
    }
    tag(OverconstrainedError, 'OverconstrainedError');

    // ---- the list ----------------------------------------------------------

    // The default of each kind comes first.
    function deviceList() {
        const all = M.devices();
        return ['audioinput', 'audiooutput'].flatMap((kind) => {
            const some = all.filter((d) => d.kind === kind);
            return some.filter((d) => d.isDefault).concat(some.filter((d) => !d.isDefault));
        });
    }

    let making = null;
    class MediaDeviceInfo {
        #d;
        constructor() {
            if (!making) throw new TypeError('Illegal constructor');
            this.#d = making;
        }
        get deviceId() { return this.#d.id; }
        get kind() { return this.#d.kind; }
        get label() { return this.#d.name; }
        get groupId() { return ''; }
        toJSON() { return { deviceId: this.deviceId, kind: this.kind, label: this.label, groupId: '' }; }
    }
    class InputDeviceInfo extends MediaDeviceInfo {
        getCapabilities() { return capabilitiesOf(this.deviceId); }
    }
    tag(MediaDeviceInfo, 'MediaDeviceInfo');
    tag(InputDeviceInfo, 'InputDeviceInfo');

    function infoOf(d) {
        making = d;
        try {
            return d.kind === 'audioinput' ? new InputDeviceInfo() : new MediaDeviceInfo();
        } finally {
            making = null;
        }
    }

    // ---- constraints -------------------------------------------------------

    const CHANNELS = { min: 1, max: 2 }, RATES = { min: 8000, max: 192000 };
    const SWITCHES = ['echoCancellation', 'noiseSuppression', 'autoGainControl'];
    const SUPPORTED = ['deviceId', 'groupId', ...SWITCHES, 'channelCount', 'sampleRate'];

    const capabilitiesOf = (deviceId) => ({
        deviceId, groupId: '',
        echoCancellation: [true, false], noiseSuppression: [true, false], autoGainControl: [true, false],
        channelCount: { ...CHANNELS }, sampleRate: { ...RATES },
    });

    // A constraint as {exact, ideal, min, max}: a bare value is an ideal one.
    const spread = (v) => (missing(v) ? {} : typeof v === 'object' && !Array.isArray(v) ? v : { ideal: v });

    function numberFor(name, constraint, range, otherwise) {
        const c = spread(constraint);
        for (const key of ['exact', 'ideal', 'min', 'max']) {
            if (c[key] !== undefined && !Number.isFinite(Number(c[key]))) throw new TypeError(name + ' is not a number');
        }
        const low = Math.max(range.min, c.min === undefined ? range.min : Number(c.min));
        const high = Math.min(range.max, c.max === undefined ? range.max : Number(c.max));
        if (low > high) throw new OverconstrainedError(name, name + ': there is none in that range');
        if (c.exact !== undefined) {
            const n = Number(c.exact);
            if (!Number.isInteger(n) || n < low || n > high) throw new OverconstrainedError(name, name + ': it cannot be ' + n);
            return n;
        }
        const ideal = c.ideal === undefined ? otherwise : Number(c.ideal);
        return Math.round(Math.min(high, Math.max(low, ideal)));
    }

    function switchFor(constraint, otherwise) {
        const c = spread(constraint);
        if (c.exact !== undefined) return !!c.exact;
        return c.ideal === undefined ? otherwise : !!c.ideal;
    }

    const listOf = (v) => (v === undefined ? [] : Array.isArray(v) ? v.map(named) : [named(v)]);

    // '' is the default; an id is followed by nobody but its device.
    function deviceFor(constraint, inputs) {
        const c = spread(constraint);
        const there = (id) => id === '' || inputs.some((d) => d.id === id);
        if (c.exact !== undefined) {
            const id = listOf(c.exact).find(there);
            if (id === undefined) throw new OverconstrainedError('deviceId', 'there is no such microphone');
            return id;
        }
        const id = listOf(c.ideal).find(there);
        return id === undefined ? '' : id;
    }

    // What `constraints` make of what there is: `now` is what stays where they say nothing.
    function choose(constraints, now) {
        const c = missing(constraints) || typeof constraints !== 'object' ? {} : constraints;
        const group = spread(c.groupId);
        if (group.exact !== undefined && !listOf(group.exact).includes('')) {
            throw new OverconstrainedError('groupId', 'devices are in no groups here');
        }
        return {
            echo: switchFor(c.echoCancellation, now.echo),
            noise: switchFor(c.noiseSuppression, now.noise),
            gain: switchFor(c.autoGainControl, now.gain),
            channels: numberFor('channelCount', c.channelCount, CHANNELS, now.channels),
            rate: numberFor('sampleRate', c.sampleRate, RATES, now.rate),
        };
    }

    // ---- a microphone ------------------------------------------------------

    const live = new Set();     // the open ones

    class InputSource extends Source {
        constructor(device, wanted) {
            super('audio');
            this.device = device;       // '' follows the default
            this.wanted = wanted;
            this.id = 0;
            this.fresh = false;
            this.sent = new Map();      // encoders it goes to -> the track each sends
        }

        open() {
            const w = this.wanted;
            const id = M.openInput(this.device, w.echo, w.noise, w.gain, w.channels, w.rate);
            if (typeof id !== 'number') throw domError('NotReadableError', 'getUserMedia: ' + id);
            this.id = id;
            live.add(this);
            watch();
        }
        close() {
            if (!this.id) return;
            const id = this.id;
            this.id = 0;
            live.delete(this);
            M.closeInput(id);
        }

        update() {
            super.update();
            if (!this.tracks.size) this.close();
        }

        look(time) {
            const samples = this.id ? M.readInput(this.id) : null;
            if (!samples) return this.end();    // the host took it back
            // What came while nobody took is not for who takes now.
            const kept = this.fresh;
            this.fresh = true;
            if (!kept || !samples.length) return;
            const { channels, rate } = this.wanted;
            this.give({ kind: 'audio', timestamp: time - samples.length / channels / rate * 1e6, samples, rate, channels });
        }
        stopped() { this.fresh = false; }

        attach(track, sound) {
            const id = this.id;
            if (!id) return () => {};
            const token = M.attachInput(id, sound);
            return () => { if (this.id === id) M.detachInput(id, token); };
        }

        // To the encoder of a peer connection, silent while the track is disabled.
        send(track, native) {
            const { id } = this;
            const token = id ? native.hear(id, g.performance.now() * 1000) : 0;
            if (!token) return null;
            this.sent.set(native, track);
            this.refresh();
            return () => {
                this.sent.delete(native);
                if (this.id === id) M.detachInput(id, token);
            };
        }
        refresh() { for (const [native, track] of this.sent) native.enable(track.enabled); }

        settings() {
            const s = this.id ? M.inputState(this.id) : null;
            const w = this.wanted;
            return {
                deviceId: (s && s.device) || this.device, groupId: '',
                echoCancellation: w.echo, noiseSuppression: w.noise, autoGainControl: w.gain,
                channelCount: w.channels, sampleRate: w.rate, latency: s ? s.latency : 0,
            };
        }
        capabilities() { return capabilitiesOf(this.settings().deviceId); }

        // The switches change as it runs; another device, rate or number of
        // channels is another getUserMedia.
        constrain(constraints) {
            const w = choose(constraints, this.wanted);
            const fixed = (name, wants, is) => {
                const c = spread(constraints && constraints[name]);
                if (wants !== is && (c.exact !== undefined || c.min !== undefined || c.max !== undefined)) {
                    throw new OverconstrainedError(name, name + ': an open microphone keeps its own');
                }
            };
            fixed('channelCount', w.channels, this.wanted.channels);
            fixed('sampleRate', w.rate, this.wanted.rate);
            const device = spread(constraints && constraints.deviceId).exact;
            const own = [this.device, this.settings().deviceId];
            if (device !== undefined && !listOf(device).some((id) => own.includes(id))) {
                throw new OverconstrainedError('deviceId', 'deviceId: an open microphone keeps its own');
            }
            Object.assign(this.wanted, { echo: w.echo, noise: w.noise, gain: w.gain });
            if (this.id) M.setInput(this.id, w.echo, w.noise, w.gain);
        }

        // Whether it is still there.
        check(inputs) {
            const s = this.id ? M.inputState(this.id) : null;
            if (!s) return;
            const gone = this.device !== '' && !s.open && !inputs.some((d) => d.id === this.device);
            if (s.revoked || gone) this.end();
            else mute(this, !s.open);
        }
    }

    async function capture(constraints) {
        const c = missing(constraints) ? {} : constraints;
        const wants = (v) => !missing(v) && v !== false;
        if (!wants(c.audio) && !wants(c.video)) throw new TypeError('getUserMedia: neither audio nor video is asked for');
        if (wants(c.video)) throw domError('NotFoundError', 'getUserMedia: there is no camera here');
        const refused = M.mayRecord();
        if (refused) throw domError('NotAllowedError', refused);

        const inputs = deviceList().filter((d) => d.kind === 'audioinput');
        if (!inputs.length) throw domError('NotFoundError', 'getUserMedia: there is no microphone');
        const asked = typeof c.audio === 'object' ? c.audio : {};
        const device = deviceFor(asked.deviceId, inputs);
        const source = new InputSource(device, choose(asked, { echo: true, noise: true, gain: true, channels: 1, rate: 48000 }));
        source.open();
        try {
            const until = g.performance.now() + OPEN_MS;
            for (;;) {
                const s = source.id ? M.inputState(source.id) : null;
                if (s && s.open) break;
                if (!s || s.revoked) throw domError('NotAllowedError', 'getUserMedia: the microphone was taken back');
                if (s.error || g.performance.now() > until) {
                    throw domError('NotReadableError', 'getUserMedia: ' + (s.error || 'the microphone does not open'));
                }
                await wait(10);
            }
            const from = inputs.find((d) => (device ? d.id === device : d.isDefault)) || inputs[0];
            const track = makeTrack(MediaStreamTrack, source, from.name);
            if (typeof c.audio === 'object') M.capture.ownTrack(track).constraints = Object.assign({}, c.audio);
            return new (streamClass())([track]);
        } catch (e) {
            source.close();
            throw e;
        }
    }

    // ---- looking after them ------------------------------------------------

    let listening = false;      // for devicechange
    let known = '';
    let timer = 0;
    const listKey = (list) => JSON.stringify(list.map((d) => [d.kind, d.id, d.name, d.isDefault]));

    function watch() {
        if (!timer && (listening || live.size)) timer = g.setTimeout(poll, POLL_MS);
    }
    function poll() {
        timer = 0;
        try {
            const list = deviceList();
            const inputs = list.filter((d) => d.kind === 'audioinput');
            for (const source of Array.from(live)) source.check(inputs);
            const key = listKey(list);
            if (listening && key !== known) {
                known = key;
                devices.dispatchEvent(new Event('devicechange'));
            }
        } catch (e) {
            report(e);
        }
        watch();
    }

    // ---- navigator.mediaDevices --------------------------------------------

    let first = true;
    class MediaDevices extends EventTarget {
        constructor() {
            if (!first) throw new TypeError('Illegal constructor');
            super();
            first = false;
        }
        enumerateDevices() {
            return new Promise((resolve) => { resolve(deviceList().map(infoOf)); });
        }
        getSupportedConstraints() { return Object.fromEntries(SUPPORTED.map((name) => [name, true])); }
        getUserMedia(constraints) {
            try {
                streamClass();      // brings in the audio API, and with it the function below
                return g.__nativeGetUserMedia(constraints);
            } catch (e) {
                return Promise.reject(e);
            }
        }
        addEventListener(type, listener, options) {
            super.addEventListener(type, listener, options);
            if (String(type) !== 'devicechange' || missing(listener) || listening) return;
            listening = true;
            known = listKey(deviceList());
            watch();
        }
    }
    tag(MediaDevices, 'MediaDevices');
    handler(MediaDevices, 'devicechange');
    const devices = new MediaDevices();
    Object.defineProperty(nav, 'mediaDevices', { get() { return devices; }, enumerable: true, configurable: true });

    // ---- outputs -----------------------------------------------------------

    function method(C, name, fn) {
        Object.defineProperty(C.prototype, name, { value: fn, writable: true, enumerable: true, configurable: true });
    }
    function getter(C, name, get) {
        Object.defineProperty(C.prototype, name, { get, enumerable: true, configurable: true });
    }
    function outputFor(id) {
        const device = named(id);
        if (device && !M.devices().some((d) => d.kind === 'audiooutput' && d.id === device)) {
            throw domError('NotFoundError', 'setSinkId: there is no such output');
        }
        return device;
    }

    // Every context plays into the one mix the page has.
    const sinkHandlers = new WeakMap();
    function extendAudioContext(C) {
        if (typeof C !== 'function') return;
        method(C, 'setSinkId', async function setSinkId(id) {
            if (!missing(id) && typeof id === 'object') {
                throw domError('NotSupportedError', 'setSinkId: a context always has an output here');
            }
            const device = outputFor(id);
            if (device === M.output()) return;
            M.setOutput(device);
            const h = sinkHandlers.get(this);
            if (h) h.call(this, new Event('sinkchange'));
        });
        getter(C, 'sinkId', () => M.output());
        Object.defineProperty(C.prototype, 'onsinkchange', {
            get() { return sinkHandlers.get(this) || null; },
            set(fn) {
                if (typeof fn === 'function') sinkHandlers.set(this, fn);
                else sinkHandlers.delete(this);
            },
            enumerable: true, configurable: true,
        });
    }

    const elementSinks = new WeakMap();
    if (typeof g.HTMLMediaElement === 'function') {
        method(g.HTMLMediaElement, 'setSinkId', async function setSinkId(id) {
            const device = outputFor(id);
            if (device === (elementSinks.get(this) || '')) return;
            const why = M.elementOutput(this, device);
            if (why) throw domError('AbortError', 'setSinkId: ' + why);
            elementSinks.set(this, device);
        });
        getter(g.HTMLMediaElement, 'sinkId', function () { return elementSinks.get(this) || ''; });
    }

    // broaudio has just made its classes: getUserMedia is this one, not the
    // engine's single microphone.
    const extendMediaStream = M.extendMediaStream;
    M.extendMediaStream = (Native) => {
        const C = extendMediaStream(Native);
        delete devices.getUserMedia;
        g.__nativeGetUserMedia = capture;
        extendAudioContext(g.AudioContext);
        return C;
    };

    // ---- levels ------------------------------------------------------------

    const meters = new Map();   // device -> {id, asked}
    let sweeping = 0;
    function sweep() {
        sweeping = 0;
        const now = g.performance.now();
        for (const [device, m] of Array.from(meters)) {
            if (now - m.asked < LEVEL_MS) continue;
            M.closeMeter(m.id);
            meters.delete(device);
        }
        if (meters.size) sweeping = g.setTimeout(sweep, LEVEL_MS / 2);
    }

    // bro.audio.inputLevel(device): {rms, peak}, or null while it does not hear.
    M.inputLevel = (id) => {
        const device = named(id);
        let m = meters.get(device);
        if (!m) {
            const refused = M.mayRecord();
            if (refused) throw domError('NotAllowedError', refused);
            const opened = M.openMeter(device);
            if (typeof opened !== 'number') throw domError('NotReadableError', 'inputLevel: ' + opened);
            meters.set(device, m = { id: opened, asked: 0 });
            if (!sweeping) sweeping = g.setTimeout(sweep, LEVEL_MS / 2);
        }
        m.asked = g.performance.now();
        const read = M.readMeter(m.id);
        return read && read[2] ? { rms: read[0], peak: read[1] } : null;
    };

    M.resetDevices = () => {
        live.clear();
        meters.clear();
        listening = false;
        timer = sweeping = 0;
    };

    Object.assign(g, { MediaDevices, MediaDeviceInfo, InputDeviceInfo, OverconstrainedError });
})();
