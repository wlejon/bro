// Web Serial and WebHID. See docs/devices-api.js.
(function () {
    'use strict';

    const g = globalThis;
    const kit = g.__bro_devices_kit;
    if (!kit) return;
    const { construction, fault, Link } = kit;

    // ---- what navigator.serial and navigator.hid share -------------------------

    /** The objects of a kind's devices, one for each, and their coming and going. */
    class Roster {
        #kind;
        #make;
        #objects = new Map();  // device id -> object
        #watching = false;
        constructor(kind, make) {
            this.#kind = kind;
            this.#make = make;
        }
        of(device) {
            let object = this.#objects.get(device.id);
            if (!object) this.#objects.set(device.id, object = this.#make(device));
            return object;
        }
        watch(on) {
            if (this.#watching) return;
            this.#watching = true;
            const told = (what) => (device) => { if (kit.isGiven(device.id)) on(what, this.of(device)); };
            kit.watch(this.#kind, { added: told('connect'), removed: told('disconnect') });
        }
        async given() {
            if (!kit.granted(this.#kind)) return [];
            const all = await kit.list(this.#kind);
            return all.filter((d) => kit.isGiven(d.id)).map((d) => this.of(d));
        }
    }

    const isId = (n) => Number.isInteger(n) && n >= 0 && n <= 0xFFFF;

    // ---- serial -------------------------------------------------------------------

    class SerialPort extends g.EventTarget {
        #device;
        #link = null;
        #state = 'closed';
        #connected = true;
        #fatal = false;      // the device is gone: there are no more streams
        #readable = null;
        #reader = null;      // the readable's controller
        #wanted = null;      // resolves the readable's pull
        #early = [];         // bytes that came with nobody to take them
        #writable = null;
        #writer = null;      // the writable's controller
        constructor(key, device) {
            if (key !== construction) throw new TypeError('Illegal constructor');
            super();
            this.#device = device;
        }
        get connected() { return this.#connected; }
        getInfo() {
            const d = this.#device;
            return d.vendorId >= 0 ? { usbVendorId: d.vendorId, usbProductId: d.productId } : {};
        }
        setConnected(key, connected) {
            if (key !== construction) throw new TypeError('Illegal invocation');
            this.#connected = connected;
        }

        async open(options) {
            const o = Object.assign({ dataBits: 8, stopBits: 1, parity: 'none', bufferSize: 255, flowControl: 'none' },
                                    options);
            if (this.#state !== 'closed') throw fault('InvalidStateError', 'the port is already open');
            if (!Number.isInteger(o.baudRate) || o.baudRate <= 0 || o.baudRate > 0xFFFFFFFF) {
                throw new TypeError('SerialPort.open: baudRate is a number above 0');
            }
            if (o.dataBits !== 7 && o.dataBits !== 8) throw new TypeError('SerialPort.open: dataBits is 7 or 8');
            if (o.stopBits !== 1 && o.stopBits !== 2) throw new TypeError('SerialPort.open: stopBits is 1 or 2');
            if (!['none', 'even', 'odd'].includes(o.parity)) throw new TypeError('SerialPort.open: no such parity');
            if (!['none', 'hardware'].includes(o.flowControl)) throw new TypeError('SerialPort.open: no such flowControl');
            if (!(o.bufferSize > 0)) throw new TypeError('SerialPort.open: bufferSize is a number above 0');
            if (!kit.isGiven(this.#device.id)) throw fault('InvalidStateError', 'the port was forgotten');
            kit.permission('serial', 'open ' + this.#device.name);
            this.#state = 'opening';
            this.#fatal = false;
            this.#early = [];
            const link = new Link({
                data: (bytes) => this.#received(bytes),
                trouble: (error) => this.#failReading(error),
                lost: (error) => this.#lost(error),
            });
            try {
                await link.open('serial', this.#device.id, o);
            } catch (error) {
                this.#state = 'closed';
                throw error;
            }
            this.#link = link;
            this.#state = 'opened';
        }

        get readable() {
            if (this.#readable || this.#state !== 'opened' || this.#fatal) return this.#readable;
            this.#readable = new g.ReadableStream({
                start: (controller) => { this.#reader = controller; },
                pull: () => new Promise((resolve) => {
                    this.#wanted = resolve;
                    if (this.#early.length) this.#received(this.#early.shift());
                    else this.#link.want();
                }),
                cancel: () => {
                    this.#endReading();
                    this.#early = [];
                    return this.#link.run('discard', 1).then(() => undefined);
                },
            });
            return this.#readable;
        }
        #received(bytes) {
            if (!this.#reader || !this.#wanted) {
                this.#early.push(bytes);
                return;
            }
            const wanted = this.#wanted;
            this.#wanted = null;
            this.#reader.enqueue(bytes);
            wanted();
        }
        #endReading() {
            const wanted = this.#wanted;
            this.#readable = this.#reader = this.#wanted = null;
            if (wanted) wanted();
        }
        #failReading(error) {
            const controller = this.#reader;
            if (!controller) return;
            controller.error(error);
            this.#endReading();
        }

        get writable() {
            if (this.#writable || this.#state !== 'opened' || this.#fatal) return this.#writable;
            const link = this.#link;
            const over = () => { this.#writable = this.#writer = null; };
            this.#writable = new g.WritableStream({
                start: (controller) => { this.#writer = controller; },
                write: async (chunk) => {
                    try {
                        await link.run('write', 0, 0, kit.bytesOf(chunk, 'SerialPort.writable'));
                    } catch (error) {
                        over();  // the next one is a new stream
                        throw error;
                    }
                },
                close: async () => {
                    over();
                    await link.run('drain');
                },
                abort: async () => {
                    over();
                    link.drop();
                    await link.run('discard', 2);
                },
            });
            return this.#writable;
        }

        #lost(error) {
            this.#fatal = true;
            this.#failReading(error);
            const writer = this.#writer;
            this.#writable = this.#writer = null;
            if (writer) writer.error(error);
        }

        #needOpen() {
            if (this.#state !== 'opened') throw fault('InvalidStateError', 'the port is not open');
        }
        async setSignals(signals = {}) {
            this.#needOpen();
            let which = 0;
            let on = 0;
            const take = (value, bit) => {
                if (value === undefined) return;
                which |= bit;
                if (value) on |= bit;
            };
            take(signals.dataTerminalReady, 1);
            take(signals.requestToSend, 2);
            take(signals.break, 4);
            if (!which) throw new TypeError('SerialPort.setSignals: name a signal');
            await this.#link.run('setSignals', which, on);
        }
        async getSignals() {
            this.#needOpen();
            const { number } = await this.#link.run('getSignals');
            return { dataCarrierDetect: (number & 4) !== 0, clearToSend: (number & 1) !== 0,
                     ringIndicator: (number & 8) !== 0, dataSetReady: (number & 2) !== 0 };
        }

        async close() {
            this.#needOpen();
            if ((this.#readable && this.#readable.locked) || (this.#writable && this.#writable.locked)) {
                throw new TypeError('SerialPort.close: a stream is locked');
            }
            this.#state = 'closing';
            const link = this.#link;
            const quiet = () => undefined;  // the port closes whatever its streams say
            if (this.#readable) await this.#readable.cancel().catch(quiet);
            if (this.#writable) await this.#writable.abort().catch(quiet);
            await link.close();
            this.#link = null;
            this.#state = 'closed';
        }
        async forget() {
            kit.takeBack(this.#device.id);
            if (this.#state !== 'opened') return;
            const link = this.#link;
            this.#lost(fault('NetworkError', 'the port was forgotten'));
            this.#link = null;
            this.#state = 'closed';
            await link.close();
        }
        get [Symbol.toStringTag]() { return 'SerialPort'; }
    }
    kit.handlers(SerialPort.prototype, ['connect', 'disconnect']);

    const ports = new Roster('serial', (device) => new SerialPort(construction, device));

    class Serial extends g.EventTarget {
        constructor(key) {
            if (key !== construction) throw new TypeError('Illegal constructor');
            super();
        }
        #watch() {
            ports.watch((type, port) => {
                port.setConnected(construction, type === 'connect');
                port.dispatchEvent(new g.Event(type));
                kit.dispatchAs(this, new g.Event(type), port);
            });
        }
        addEventListener(...args) {
            this.#watch();
            super.addEventListener(...args);
        }
        async getPorts() {
            this.#watch();
            return ports.given();
        }
        async requestPort(options = {}) {
            const filters = options.filters || [];
            for (const f of filters) {
                if (f.usbVendorId === undefined ? f.usbProductId !== undefined || f.bluetoothServiceClassId === undefined
                                                : !isId(f.usbVendorId)) {
                    throw new TypeError('Serial.requestPort: a filter needs a usbVendorId');
                }
            }
            kit.permission('serial', 'choose a serial port');
            this.#watch();
            const fits = (d) => !filters.length || filters.some((f) => f.usbVendorId !== undefined &&
                f.usbVendorId === d.vendorId && (f.usbProductId === undefined || f.usbProductId === d.productId));
            const device = await kit.chooseListed('serial', 'Connect to a serial port', fits);
            if (!device) throw fault('NotFoundError', 'no port was chosen');
            kit.give(device);
            return ports.of(device);
        }
        get [Symbol.toStringTag]() { return 'Serial'; }
    }
    kit.handlers(Serial.prototype, ['connect', 'disconnect']);

    // ---- HID ------------------------------------------------------------------------

    class HIDConnectionEvent extends g.Event {
        #device;
        constructor(type, init) {
            super(type, init);
            if (!init || !(init.device instanceof HIDDevice)) throw new TypeError('HIDConnectionEvent: a device is needed');
            this.#device = init.device;
        }
        get device() { return this.#device; }
        get [Symbol.toStringTag]() { return 'HIDConnectionEvent'; }
    }
    class HIDInputReportEvent extends g.Event {
        #init;
        constructor(type, init) {
            super(type, init);
            if (!init || !(init.device instanceof HIDDevice) || !(init.data instanceof DataView)) {
                throw new TypeError('HIDInputReportEvent: a device, a reportId and a DataView are needed');
            }
            this.#init = init;
        }
        get device() { return this.#init.device; }
        get reportId() { return this.#init.reportId; }
        get data() { return this.#init.data; }
        get [Symbol.toStringTag]() { return 'HIDInputReportEvent'; }
    }

    class HIDDevice extends g.EventTarget {
        #device;
        #link = null;
        #opening = false;
        constructor(key, device) {
            if (key !== construction) throw new TypeError('Illegal constructor');
            super();
            this.#device = device;
        }
        get opened() { return this.#link !== null; }
        get vendorId() { return Math.max(0, this.#device.vendorId); }
        get productId() { return Math.max(0, this.#device.productId); }
        get productName() { return this.#device.name; }
        get collections() { return this.#device.collections; }

        async open() {
            if (this.#link || this.#opening) throw fault('InvalidStateError', 'the device is already open');
            if (!kit.isGiven(this.#device.id)) throw fault('NotAllowedError', 'the device was forgotten');
            kit.permission('hid', 'open ' + this.#device.name);
            this.#opening = true;
            const link = new Link({
                data: (bytes, reportId) => this.dispatchEvent(new HIDInputReportEvent('inputreport', {
                    device: this, reportId, data: kit.viewOf(bytes),
                })),
                lost: () => { this.close(); },
            });
            try {
                await link.open('hid', this.#device.id);
                this.#link = link;
            } finally {
                this.#opening = false;
            }
        }
        async close() {
            const link = this.#link;
            this.#link = null;
            if (link) await link.close();
        }
        async forget() {
            kit.takeBack(this.#device.id);
            await this.close();
        }
        async #run(op, reportId, data) {
            if (!this.#link) throw fault('InvalidStateError', 'the device is not open');
            if (!Number.isInteger(reportId) || reportId < 0 || reportId > 255) {
                throw new TypeError('HIDDevice: a report id is a number from 0 to 255');
            }
            return this.#link.run(op, reportId, 0, data);
        }
        async sendReport(reportId, data) { await this.#run('output', reportId, kit.bytesOf(data, 'sendReport')); }
        async sendFeatureReport(reportId, data) {
            await this.#run('feature', reportId, kit.bytesOf(data, 'sendFeatureReport'));
        }
        async receiveFeatureReport(reportId) {
            return kit.viewOf((await this.#run('getFeature', reportId, null)).bytes);
        }
        get [Symbol.toStringTag]() { return 'HIDDevice'; }
    }
    kit.handlers(HIDDevice.prototype, ['inputreport']);

    const hids = new Roster('hid', (device) => new HIDDevice(construction, device));

    function checkHidFilters(filters) {
        for (const f of filters) {
            const ok = (f.productId === undefined || f.vendorId !== undefined) &&
                       (f.usage === undefined || f.usagePage !== undefined) &&
                       (f.vendorId !== undefined || f.usagePage !== undefined);
            if (!ok) throw new TypeError('HID.requestDevice: a filter names a vendorId or a usagePage');
        }
    }
    const hidFits = (d, f) => (f.vendorId === undefined || f.vendorId === d.vendorId) &&
        (f.productId === undefined || f.productId === d.productId) &&
        (f.usagePage === undefined || d.collections.some((c) =>
            c.usagePage === f.usagePage && (f.usage === undefined || c.usage === f.usage)));

    class HID extends g.EventTarget {
        constructor(key) {
            if (key !== construction) throw new TypeError('Illegal constructor');
            super();
        }
        #watch() {
            hids.watch((type, device) => {
                if (type === 'disconnect') device.close();
                this.dispatchEvent(new HIDConnectionEvent(type, { device }));
            });
        }
        addEventListener(...args) {
            this.#watch();
            super.addEventListener(...args);
        }
        async getDevices() {
            this.#watch();
            return hids.given();
        }
        async requestDevice(options) {
            if (!options || !Array.isArray(options.filters)) throw new TypeError('HID.requestDevice: filters are needed');
            const { filters, exclusionFilters = [] } = options;
            checkHidFilters(filters);
            checkHidFilters(exclusionFilters);
            kit.permission('hid', 'choose a HID device');
            this.#watch();
            const fits = (d) => (!filters.length || filters.some((f) => hidFits(d, f))) &&
                                !exclusionFilters.some((f) => hidFits(d, f));
            const chosen = await kit.chooseListed('hid', 'Connect to a HID device', fits);
            if (!chosen) return [];
            // Each interface of the device is one of its own.
            const all = (await kit.list('hid')).filter((d) => d.group === chosen.group);
            all.forEach((d) => kit.give(d));
            return all.map((d) => hids.of(d));
        }
        get [Symbol.toStringTag]() { return 'HID'; }
    }
    kit.handlers(HID.prototype, ['connect', 'disconnect']);

    kit.onNavigator('serial', new Serial(construction));
    kit.onNavigator('hid', new HID(construction));
    Object.assign(g, { Serial, SerialPort, HID, HIDDevice, HIDConnectionEvent, HIDInputReportEvent });
})();
