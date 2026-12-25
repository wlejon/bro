// What serial, HID, MIDI and Bluetooth share (devices_*.js): requests and
// events over host_devices.cpp, permission, the picker, which devices the app
// was given, and bro.devices. See docs/devices-api.js.
(function () {
    'use strict';

    const g = globalThis;
    const native = g.__bro_devices;
    if (!native) return;

    const construction = {};
    const fault = (name, message) => new g.DOMException(message, name);

    // ---- requests and connections --------------------------------------------

    let lastRequest = 0;
    const pending = new Map();   // request -> {resolve, reject}
    const links = new Map();     // connection -> Link
    const watchers = new Map();  // kind -> [{added, removed}]
    const loopbacks = new Map(); // number -> DeviceLoopback
    let onFound = null;          // a scan's

    /** `start` is given a request's number; its reply settles the promise. */
    function ask(start) {
        const request = ++lastRequest;
        return new Promise((resolve, reject) => {
            pending.set(request, { resolve, reject });
            start(request);
        });
    }

    function settle(request, error, reply) {
        const p = pending.get(request);
        if (!p) return;
        pending.delete(request);
        if (error) p.reject(error);
        else p.resolve(reply);
    }

    /** An open device. `on` has data(bytes, number, age), trouble(error) and lost(error). */
    class Link {
        #number = 0;
        #on;
        constructor(on) { this.#on = on; }
        open(kind, id, o = {}) {
            return ask((request) => {
                this.#number = native.open(request, kind, id, o.baudRate || 0, o.dataBits || 8, o.stopBits || 1,
                                           o.parity || 'none', o.flowControl === 'hardware', o.bufferSize || 0);
                if (this.#number) links.set(this.#number, this);
                else settle(request, fault('NotAllowedError', 'the app may not use the device'));
            }).catch((error) => {
                this.close();
                throw error;
            });
        }
        run(op, a = 0, b = 0, bytes = null, delay = 0) {
            return ask((request) => native.run(this.#number, request, op, a, b, bytes, delay));
        }
        /** run(), of which nothing is heard. */
        send(op, bytes, delay) { native.run(this.#number, 0, op, 0, 0, bytes, delay); }
        want() { native.want(this.#number); }
        drop() { native.drop(this.#number); }
        close() {
            const number = this.#number;
            if (!number) return Promise.resolve();
            this.#number = 0;
            links.delete(number);
            return ask((request) => native.close(number, request));
        }
        tell(what, ...args) { if (this.#on[what]) this.#on[what](...args); }
    }

    native.on((what, target, number, text, bytes, age, errorName, errorMessage) => {
        const error = errorName ? fault(errorName, errorMessage) : null;
        switch (what) {
        case 'reset':
            pending.clear();
            links.clear();
            loopbacks.clear();
            onFound = null;
            answers.length = 0;
            native.reset();
            for (const kind of watchers.keys()) native.watch(kind);
            break;
        case 'reply': settle(target, error, { number, text, bytes }); break;
        case 'data': if (links.has(target)) links.get(target).tell('data', bytes, number, age); break;
        case 'trouble': if (links.has(target)) links.get(target).tell('trouble', error); break;
        case 'lost': if (links.has(target)) links.get(target).tell('lost', error); break;
        case 'found': if (onFound) onFound(JSON.parse(text)); break;
        case 'loopback': if (loopbacks.has(target)) loopbacks.get(target).tell(construction, text, number, bytes); break;
        default: {  // added, removed
            const device = JSON.parse(text);
            for (const w of watchers.get(device.kind) || []) w[what](device);
        }
        }
    });

    function watch(kind, on) {
        if (!watchers.has(kind)) watchers.set(kind, []);
        watchers.get(kind).push(on);
        native.watch(kind);
    }

    const list = (kind) => ask((request) => native.list(request, kind)).then((r) => JSON.parse(r.text));

    // ---- permission, and the devices the app was given -------------------------

    /** Throws unless the app may use `capability`; asks the user when it is undecided. */
    function permission(capability, what) {
        const why = native.permission(capability, what);
        if (why) throw fault('NotAllowedError', why);
    }

    let given = null;  // device id -> what is kept: the id, or {id, ...} as JSON
    function gifts() {
        if (given) return given;
        given = new Map();
        for (const kept of native.picks()) {
            let id = kept;
            if (kept[0] === '{') {
                try { id = JSON.parse(kept).id; } catch (e) { continue; }
            }
            given.set(id, kept);
        }
        return given;
    }
    /** `extra` is kept with the device's id and comes back from gift(). */
    function give(device, extra) {
        const kept = extra ? JSON.stringify(Object.assign({ id: device.id }, extra)) : device.id;
        const old = gifts().get(device.id);
        if (old === kept) return;
        if (!device.loopback && old) native.pick(old, false);
        gifts().set(device.id, kept);
        if (!device.loopback) native.pick(kept, true);  // a loopback ends with the program
    }
    function takeBack(id) {
        const kept = gifts().get(id);
        if (!kept) return;
        gifts().delete(id);
        native.pick(kept, false);
    }
    function gift(id) {
        const kept = gifts().get(id);
        return kept && kept[0] === '{' ? JSON.parse(kept) : null;
    }

    // ---- choosing ---------------------------------------------------------------

    const answers = [];  // bro.devices.setPicked's

    /**
     * The user's choice among devices, or null. `source(update)` calls
     * update(devices, last) as it learns of them and returns what stops it.
     */
    function choose(title, source) {
        return new Promise((resolve) => {
            let stop = null;
            let over = false;
            const done = (device) => {
                if (over) return;
                over = true;
                if (stop) stop();
                resolve(device);
            };
            const show = native.headless() ? answerer(done) : picker(title, done);
            if (over) return;
            stop = source((devices, last) => { if (!over) show(devices, last); });
            if (over) stop();
        });
    }

    function answerer(done) {
        const answer = answers.length ? answers.shift() : null;
        if (answer === null) done(null);
        return (devices, last) => {
            const found = devices.find((d) => d.id === answer || d.group === answer || d.name === answer);
            if (found || last) done(found || null);
        };
    }

    const kStyle = `
        :host { font: 14px/1.4 system-ui, sans-serif; color: #1c1d21; }
        .box { width: 380px; display: flex; flex-direction: column; gap: 12px; }
        .title { font-size: 15px; font-weight: 600; }
        .list { height: 220px; overflow-y: auto; border: 1px solid #c9ccd3; border-radius: 6px; padding: 4px; }
        .item { display: block; width: 100%; box-sizing: border-box; text-align: left; border: 0; border-radius: 4px;
                padding: 7px 9px; background: transparent; color: inherit; font: inherit; }
        .item:hover, .item:focus { background: #dfe8fb; }
        .detail { color: #63666f; font-size: 12px; }
        .empty { color: #63666f; padding: 7px 9px; }
        .row { display: flex; justify-content: flex-end; }
        .cancel { padding: 6px 16px; border: 1px solid #b4b8c1; border-radius: 6px; background: #f3f4f6;
                  color: inherit; font: inherit; }`;

    // The page is not let into the shadow, and a click it makes is not the user's.
    function picker(title, done) {
        const doc = g.document;
        if (!doc || !doc.body) {
            done(null);
            return null;
        }
        const make = (tag, name, text) => {
            const e = doc.createElement(tag);
            if (name) e.className = name;
            if (text) e.textContent = text;
            return e;
        };
        const dialog = make('dialog');
        dialog.style.cssText = 'padding:18px;border:1px solid #b4b8c1;border-radius:10px;background:#fff;';
        const holder = make('div');
        const shadow = holder.attachShadow({ mode: 'closed' });
        const box = make('div', 'box');
        const items = make('div', 'list');
        const row = make('div', 'row');
        const cancel = make('button', 'cancel', 'Cancel');
        shadow.append(make('style', '', kStyle), box);
        box.append(make('div', 'title', title), items, row);
        row.append(cancel);
        dialog.append(holder);

        const finish = (device) => {
            dialog.remove();
            done(device);
        };
        const chosen = (event, device) => { if (event.isTrusted) finish(device); };
        cancel.addEventListener('click', (e) => chosen(e, null));
        dialog.addEventListener('close', () => finish(null));
        doc.body.append(dialog);
        dialog.showModal();

        const shown = new Map();  // device id -> its button
        const empty = make('div', 'empty', 'Looking for devices');
        items.append(empty);
        return (devices, last) => {
            for (const [id, button] of shown) {
                if (devices.some((d) => d.id === id)) continue;
                button.remove();
                shown.delete(id);
            }
            for (const d of devices) {
                const name = d.name || 'Unnamed device';
                const old = shown.get(d.id);
                if (old) {
                    if (old.firstChild.textContent !== name) old.firstChild.textContent = name;
                    continue;
                }
                const button = make('button', 'item');
                const four = (n) => n.toString(16).padStart(4, '0');
                const detail = [d.manufacturer, d.vendorId >= 0 ? four(d.vendorId) + ':' + four(d.productId) : ''];
                button.append(make('div', '', name), make('div', 'detail', detail.filter(Boolean).join('  ')));
                button.addEventListener('click', (e) => chosen(e, d));
                items.append(button);
                shown.set(d.id, button);
            }
            empty.textContent = last ? 'No device was found' : 'Looking for devices';
            empty.style.display = shown.size ? 'none' : 'block';
        };
    }

    /** Choose among the devices of `kind` that `fits` holds for, as they come and go. */
    async function chooseListed(kind, title, fits) {
        let devices = await list(kind);
        let update = null;
        const refresh = () => { if (update) update(devices.filter(fits), true); };
        const own = {
            added(d) { devices = devices.filter((x) => x.id !== d.id).concat(d); refresh(); },
            removed(d) { devices = devices.filter((x) => x.id !== d.id); refresh(); },
        };
        watch(kind, own);
        try {
            return await choose(title, (show) => {
                update = show;
                refresh();
                return () => { update = null; };
            });
        } finally {
            watchers.set(kind, watchers.get(kind).filter((w) => w !== own));
        }
    }

    // ---- what the classes are made with -------------------------------------------

    function handlers(prototype, names) {
        for (const name of names) {
            const held = new WeakMap();  // target -> {handler, listener}
            Object.defineProperty(prototype, 'on' + name, {
                get() { return held.has(this) ? held.get(this).handler : null; },
                set(value) {
                    const handler = typeof value === 'function' ? value : null;
                    const old = held.get(this);
                    if (old && handler) {
                        old.handler = handler;
                    } else if (old) {
                        this.removeEventListener(name, old.listener);
                        held.delete(this);
                    } else if (handler) {
                        const entry = { handler, listener: null };
                        entry.listener = (event) => entry.handler.call(this, event);
                        held.set(this, entry);
                        this.addEventListener(name, entry.listener);
                    }
                },
                enumerable: true, configurable: true,
            });
        }
    }

    /** A copy of a BufferSource's bytes. */
    function bytesOf(value, what) {
        if (value instanceof ArrayBuffer) return new Uint8Array(value.slice(0));
        if (ArrayBuffer.isView(value)) {
            return new Uint8Array(value.buffer.slice(value.byteOffset, value.byteOffset + value.byteLength));
        }
        throw new TypeError(what + ': an ArrayBuffer or a view of one is needed');
    }

    const viewOf = (bytes) => (bytes ? new DataView(bytes.buffer, bytes.byteOffset, bytes.byteLength)
                                     : new DataView(new ArrayBuffer(0)));

    function onNavigator(name, value) {
        Object.defineProperty(g.navigator, name, { value, enumerable: true, configurable: true, writable: false });
    }

    /** `event`, dispatched at `at`, whose target reads as `target`. */
    function dispatchAs(at, event, target) {
        Object.defineProperty(event, 'target', { value: target, configurable: true });
        at.dispatchEvent(event);
    }

    // ---- bro.devices ----------------------------------------------------------------

    class DeviceLoopbackEvent extends g.Event {
        #init;
        constructor(type, init) {
            super(type);
            this.#init = init || {};
        }
        get data() { return this.#init.data || null; }
        get reportId() { return this.#init.reportId || 0; }
        get characteristic() { return this.#init.characteristic || ''; }
        get signals() { return this.#init.signals || null; }
        get [Symbol.toStringTag]() { return 'DeviceLoopbackEvent'; }
    }

    const kKinds = { serial: ['serial'], hid: ['hid'], midi: ['midi-in', 'midi-out'], bluetooth: ['bluetooth'] };
    const kTypes = { output: 'outputreport', feature: 'featurereport', midi: 'midimessage' };

    class DeviceLoopback extends g.EventTarget {
        #type;
        #number;
        #ids;
        #name;
        #plugged = true;
        #removed = false;
        #uuids;  // handle -> a characteristic's uuid
        constructor(key, type, options) {
            if (key !== construction) throw new TypeError('Illegal constructor');
            super();
            this.#type = type;
            this.#name = options.name === undefined ? 'Loopback' : String(options.name);
            this.#uuids = new Map();
            const number = (v) => (v === undefined ? -1 : Number(v) & 0xFFFF);
            const services = type === 'bluetooth' ? this.#layOut(options.services || []) : [];
            const descriptor = options.reportDescriptor === undefined
                ? null : bytesOf(options.reportDescriptor, 'createLoopback: reportDescriptor');
            if (type === 'hid' && !descriptor) throw new TypeError('createLoopback: a HID device needs a reportDescriptor');
            const made = native.loopback(JSON.stringify({
                name: this.#name, kinds: kKinds[type], vendorId: number(options.vendorId),
                productId: number(options.productId), echo: options.echo !== false, services,
            }), descriptor);
            this.#number = made.number;
            this.#ids = made.ids;
            loopbacks.set(this.#number, this);
        }
        #layOut(services) {
            let handle = 0;
            const value = (v) => (v === undefined ? [] : Array.from(bytesOf(v, 'createLoopback: value')));
            return services.map((s) => ({
                uuid: kit.uuid('service', s.uuid),
                characteristics: (s.characteristics || []).map((c) => {
                    const uuid = kit.uuid('characteristic', c.uuid);
                    this.#uuids.set(++handle, uuid);
                    return {
                        handle, uuid, value: value(c.value),
                        properties: kit.propertyBits(c.properties || ['read']),
                        descriptors: (c.descriptors || []).map((d) => ({
                            handle: ++handle, uuid: kit.uuid('descriptor', d.uuid), value: value(d.value),
                        })),
                    };
                }),
            }));
        }
        get id() { return this.#ids[0]; }
        get name() { return this.#name; }
        get type() { return this.#type; }
        get plugged() { return this.#plugged; }
        /** Bytes from the device; `from` is a report id or a characteristic's uuid. */
        send(data, from) {
            let number = 0;
            if (this.#type === 'hid') number = Number(from) || 0;
            if (this.#type === 'bluetooth') {
                const uuid = kit.uuid('characteristic', from);
                for (const [handle, u] of this.#uuids) if (u === uuid) number = handle;
                if (!number) throw fault('NotFoundError', 'the loopback has no such characteristic');
            }
            const bytes = Array.isArray(data) ? Uint8Array.from(data) : bytesOf(data, 'send');
            return native.loopbackSend(this.#number, number, bytes);
        }
        setSignals(s) {
            native.loopbackSignals(this.#number, (s.clearToSend ? 1 : 0) | (s.dataSetReady ? 2 : 0) |
                                                 (s.dataCarrierDetect ? 4 : 0) | (s.ringIndicator ? 8 : 0));
        }
        unplug() {
            this.#plugged = false;
            native.loopbackPlug(this.#number, false);
        }
        plug() {
            if (this.#removed) throw fault('InvalidStateError', 'the loopback was removed');
            this.#plugged = true;
            native.loopbackPlug(this.#number, true);
        }
        remove() {
            this.#plugged = false;
            this.#removed = true;
            native.loopbackRemove(this.#number);
        }
        tell(key, what, number, bytes) {
            if (key !== construction) throw new TypeError('Illegal invocation');
            const init = { data: bytes || new Uint8Array(0) };
            if (this.#type === 'hid') init.reportId = number;
            if (this.#type === 'bluetooth') init.characteristic = this.#uuids.get(number);
            if (what === 'signals') {
                init.signals = { dataTerminalReady: (number & 1) !== 0, requestToSend: (number & 2) !== 0,
                                 break: (number & 4) !== 0 };
            }
            this.dispatchEvent(new DeviceLoopbackEvent(kTypes[what] || what, init));
        }
        get [Symbol.toStringTag]() { return 'DeviceLoopback'; }
    }

    const devices = {
        createLoopback(options) {
            const type = options && options.type;
            if (!Object.hasOwn(kKinds, type)) {
                throw new TypeError("createLoopback: type is 'serial', 'hid', 'midi' or 'bluetooth'");
            }
            return new DeviceLoopback(construction, type, options);
        },
        setPicked(answer) {
            if (!native.headless()) throw fault('NotAllowedError', 'setPicked: the user chooses, but in a headless run');
            answers.push(answer === null || answer === undefined ? null : String(answer));
        },
    };
    if (g.bro) Object.defineProperty(g.bro, 'devices', { value: devices, enumerable: true, configurable: true });

    const kit = {
        construction, fault, ask, Link, list, watch, permission, granted: (c) => native.granted(c),
        give, takeBack, gift, isGiven: (id) => gifts().has(id), givenIds: () => Array.from(gifts().keys()),
        choose, chooseListed, handlers, bytesOf, viewOf, onNavigator, dispatchAs,
        available: () => ask((request) => native.available(request)).then((r) => r.number !== 0),
        /** `found(device)` for each device heard, until stopScan(). */
        scan(found) {
            onFound = found;
            return ask((request) => native.scan(request));
        },
        stopScan() {
            onFound = null;
            native.stopScan();
        },
        // devices_bluetooth.js gives uuid(kind, value) and propertyBits(names).
        uuid: null, propertyBits: null,
    };
    Object.defineProperty(g, '__bro_devices_kit', { value: kit, configurable: true });
})();
