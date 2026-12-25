// Web MIDI. See docs/devices-api.js.
(function () {
    'use strict';

    const g = globalThis;
    const kit = g.__bro_devices_kit;
    if (!kit) return;
    const { construction, fault, Link } = kit;

    class MIDIMessageEvent extends g.Event {
        #data;
        constructor(type, init) {
            super(type, init);
            this.#data = (init && init.data) || null;
        }
        get data() { return this.#data; }
        get [Symbol.toStringTag]() { return 'MIDIMessageEvent'; }
    }
    class MIDIConnectionEvent extends g.Event {
        #port;
        constructor(type, init) {
            super(type, init);
            this.#port = (init && init.port) || null;
        }
        get port() { return this.#port; }
        get [Symbol.toStringTag]() { return 'MIDIConnectionEvent'; }
    }

    // ---- one connection to a port, whoever uses it ------------------------------

    const shared = new Map();  // device id -> {link, opened, users}

    function join(device, user) {
        let s = shared.get(device.id);
        if (!s) {
            s = { users: new Set(), link: null, opened: null };
            const entry = s;
            s.link = new Link({
                data: (bytes, number, age) => { for (const u of Array.from(entry.users)) u(bytes, age); },
                lost: () => part(device, null),
            });
            shared.set(device.id, s);
            s.opened = s.link.open(device.kind, device.id).catch((error) => {
                if (shared.get(device.id) === entry) shared.delete(device.id);
                throw fault(error.name === 'NotAllowedError' ? error.name : 'InvalidAccessError', error.message);
            });
        }
        s.users.add(user);
        return s;
    }
    /** `user` is done with it; null for all of them. */
    function part(device, user) {
        const s = shared.get(device.id);
        if (!s) return Promise.resolve();
        if (user) s.users.delete(user);
        if (user && s.users.size) return Promise.resolve();
        shared.delete(device.id);
        return s.link.close();
    }

    // ---- ports --------------------------------------------------------------------

    class MIDIPort extends g.EventTarget {
        #device;
        #access;
        #state = 'connected';
        #connection = 'closed';
        #joined = null;
        #user;
        constructor(key, device, access) {
            if (key !== construction) throw new TypeError('Illegal constructor');
            super();
            this.#device = device;
            this.#access = access;
            this.#user = (bytes, age) => this.heard(construction, bytes, age);
        }
        get id() { return this.#device.id; }
        get manufacturer() { return this.#device.manufacturer; }
        get name() { return this.#device.name; }
        get type() { return this.#device.kind === 'midi-in' ? 'input' : 'output'; }
        get version() { return this.#device.version; }
        get state() { return this.#state; }
        get connection() { return this.#connection; }

        #become(state, connection) {
            if (this.#state === state && this.#connection === connection) return;
            this.#state = state;
            this.#connection = connection;
            this.dispatchEvent(new MIDIConnectionEvent('statechange', { port: this }));
            this.#access.dispatchEvent(new MIDIConnectionEvent('statechange', { port: this }));
        }
        async open() {
            if (this.#connection !== 'closed') {
                if (this.#joined) await this.#joined.opened;
                return this;
            }
            if (this.#state === 'disconnected') {
                this.#become('disconnected', 'pending');
                return this;
            }
            const joined = this.link(construction);
            try {
                await joined.opened;
            } catch (error) {
                if (this.#joined === joined) this.#joined = null;
                throw error;
            }
            if (this.#joined === joined) this.#become('connected', 'open');
            return this;
        }
        async close() {
            this.#joined = null;
            const parted = part(this.#device, this.#user);
            this.#become(this.#state, 'closed');
            await parted;
            return this;
        }

        // The module's own; a page has no key.
        link(key) {
            if (key !== construction) throw new TypeError('Illegal invocation');
            if (!this.#joined) this.#joined = join(this.#device, this.#user);
            return this.#joined;
        }
        plugged(key, device) {
            if (key !== construction) throw new TypeError('Illegal invocation');
            if (device) {
                this.#device = device;
                const again = this.#connection === 'pending';
                this.#become('connected', 'closed');
                if (again) this.open().catch(() => undefined);
                return;
            }
            this.#joined = null;
            part(this.#device, null);
            this.#become('disconnected', this.#connection === 'closed' ? 'closed' : 'pending');
        }
        heard() {}
        get [Symbol.toStringTag]() { return 'MIDIPort'; }
    }
    kit.handlers(MIDIPort.prototype, ['statechange']);

    class MIDIInput extends MIDIPort {
        #sysex;
        constructor(key, device, access, sysex) {
            super(key, device, access);
            this.#sysex = sysex;
        }
        // Listening opens it.
        addEventListener(type, ...rest) {
            super.addEventListener(type, ...rest);
            if (type === 'midimessage' && this.connection === 'closed') this.open().catch(() => undefined);
        }
        heard(key, bytes, age) {
            if (key !== construction || !bytes || (bytes[0] === 0xF0 && !this.#sysex)) return;
            const event = new MIDIMessageEvent('midimessage', { data: bytes.slice() });
            Object.defineProperty(event, 'timeStamp', { value: g.performance.now() - age, configurable: true });
            this.dispatchEvent(event);
        }
        get [Symbol.toStringTag]() { return 'MIDIInput'; }
    }
    kit.handlers(MIDIInput.prototype, ['midimessage']);

    /** The messages in `data`, whole and with a status byte each, or a throw. */
    function messagesOf(data, sysex) {
        const bytes = Array.from(data, (b) => {
            const n = Number(b);
            if (!Number.isInteger(n) || n < 0 || n > 255) throw new TypeError('MIDIOutput.send: a byte is from 0 to 255');
            return n;
        });
        const out = [];
        for (let i = 0; i < bytes.length;) {
            const status = bytes[i];
            if (status < 0x80) throw new TypeError('MIDIOutput.send: a message begins with a status byte');
            let size = 3;
            if (status === 0xF0) {
                if (!sysex) throw fault('InvalidAccessError', 'system exclusive messages were not asked for');
                const end = bytes.indexOf(0xF7, i);
                if (end < 0) throw new TypeError('MIDIOutput.send: a system exclusive message has no end');
                size = end - i + 1;
            } else if (status >= 0xF8 || status === 0xF6) {
                size = 1;
            } else if (status === 0xF4 || status === 0xF5 || status === 0xF7) {
                throw new TypeError('MIDIOutput.send: no such message');
            } else if (status === 0xF1 || status === 0xF3 || (status & 0xE0) === 0xC0) {
                size = 2;
            }
            const message = bytes.slice(i, i + size);
            if (message.length < size || message.some((b, at) => at && b >= 0x80 && !(b === 0xF7 && at === size - 1))) {
                throw new TypeError('MIDIOutput.send: a message is not whole');
            }
            out.push(Uint8Array.from(message));
            i += size;
        }
        return out;
    }

    class MIDIOutput extends MIDIPort {
        #sysex;
        constructor(key, device, access, sysex) {
            super(key, device, access);
            this.#sysex = sysex;
        }
        send(data, timestamp = 0) {
            const messages = messagesOf(data, this.#sysex);
            if (this.state === 'disconnected') throw fault('InvalidStateError', 'the port is disconnected');
            if (this.connection === 'closed') this.open().catch(() => undefined);
            const { link } = this.link(construction);
            const delay = timestamp ? Math.max(0, Number(timestamp) - g.performance.now()) : 0;
            for (const m of messages) link.send('write', m, delay);
        }
        clear() {
            if (this.connection === 'open') this.link(construction).link.drop();
        }
        get [Symbol.toStringTag]() { return 'MIDIOutput'; }
    }

    // ---- access ---------------------------------------------------------------------

    class PortMap {
        #ports;
        constructor(key, ports) {
            if (key !== construction) throw new TypeError('Illegal constructor');
            this.#ports = ports;
        }
        get size() { return this.#ports.size; }
        get(id) { return this.#ports.get(id); }
        has(id) { return this.#ports.has(id); }
        keys() { return this.#ports.keys(); }
        values() { return this.#ports.values(); }
        entries() { return this.#ports.entries(); }
        forEach(each, self) { this.#ports.forEach((port, id) => each.call(self, port, id, this)); }
        [Symbol.iterator]() { return this.#ports.entries(); }
    }
    class MIDIInputMap extends PortMap {
        get [Symbol.toStringTag]() { return 'MIDIInputMap'; }
    }
    class MIDIOutputMap extends PortMap {
        get [Symbol.toStringTag]() { return 'MIDIOutputMap'; }
    }

    class MIDIAccess extends g.EventTarget {
        #sysex;
        #ports = { 'midi-in': new Map(), 'midi-out': new Map() };
        #inputs;
        #outputs;
        constructor(key, devices, sysex) {
            if (key !== construction) throw new TypeError('Illegal constructor');
            super();
            this.#sysex = sysex;
            for (const d of devices) this.#add(d);
            this.#inputs = new MIDIInputMap(construction, this.#ports['midi-in']);
            this.#outputs = new MIDIOutputMap(construction, this.#ports['midi-out']);
        }
        #add(device) {
            const Class = device.kind === 'midi-in' ? MIDIInput : MIDIOutput;
            const port = new Class(construction, device, this, this.#sysex);
            this.#ports[device.kind].set(device.id, port);
            return port;
        }
        get inputs() { return this.#inputs; }
        get outputs() { return this.#outputs; }
        get sysexEnabled() { return this.#sysex; }
        changed(key, device, there) {
            if (key !== construction) throw new TypeError('Illegal invocation');
            let port = this.#ports[device.kind].get(device.id);
            if (port) {
                port.plugged(construction, there ? device : null);
            } else if (there) {
                port = this.#add(device);
                this.dispatchEvent(new MIDIConnectionEvent('statechange', { port }));
            }
        }
        get [Symbol.toStringTag]() { return 'MIDIAccess'; }
    }
    kit.handlers(MIDIAccess.prototype, ['statechange']);

    const accesses = [];
    let watching = false;

    async function requestMIDIAccess(options = {}) {
        const sysex = !!(options && options.sysex);
        kit.permission('midi', sysex ? 'use MIDI devices, system exclusive messages included' : 'use MIDI devices');
        if (!watching) {
            watching = true;
            const told = (there) => (device) => accesses.forEach((a) => a.changed(construction, device, there));
            for (const kind of ['midi-in', 'midi-out']) kit.watch(kind, { added: told(true), removed: told(false) });
        }
        const devices = (await Promise.all([kit.list('midi-in'), kit.list('midi-out')])).flat();
        const access = new MIDIAccess(construction, devices, sysex);
        accesses.push(access);
        return access;
    }

    kit.onNavigator('requestMIDIAccess', requestMIDIAccess);
    Object.assign(g, {
        MIDIAccess, MIDIPort, MIDIInput, MIDIOutput, MIDIInputMap, MIDIOutputMap, MIDIMessageEvent, MIDIConnectionEvent,
    });
})();
