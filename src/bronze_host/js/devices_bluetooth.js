// Web Bluetooth: a device's GATT server. See docs/devices-api.js.
(function () {
    'use strict';

    const g = globalThis;
    const kit = g.__bro_devices_kit;
    if (!kit) return;
    const { construction, fault, Link } = kit;

    // ---- uuids -------------------------------------------------------------------

    const kTail = '-0000-1000-8000-00805f9b34fb';
    const kFull = /^[0-9a-f]{8}-[0-9a-f]{4}-[0-9a-f]{4}-[0-9a-f]{4}-[0-9a-f]{12}$/;
    const short = (n) => (Number(n) >>> 0).toString(16).padStart(8, '0') + kTail;

    // The assigned names in common use; any other is given by its number.
    const kNames = {
        service: {
            generic_access: 0x1800, generic_attribute: 0x1801, immediate_alert: 0x1802, link_loss: 0x1803,
            tx_power: 0x1804, current_time: 0x1805, glucose: 0x1808, health_thermometer: 0x1809,
            device_information: 0x180A, heart_rate: 0x180D, battery_service: 0x180F, blood_pressure: 0x1810,
            human_interface_device: 0x1812, running_speed_and_cadence: 0x1814, automation_io: 0x1815,
            cycling_speed_and_cadence: 0x1816, cycling_power: 0x1818, location_and_navigation: 0x1819,
            environmental_sensing: 0x181A, body_composition: 0x181B, user_data: 0x181C, weight_scale: 0x181D,
            fitness_machine: 0x1826,
        },
        characteristic: {
            'gap.device_name': 0x2A00, 'gap.appearance': 0x2A01, alert_level: 0x2A06, tx_power_level: 0x2A07,
            battery_level: 0x2A19, temperature_measurement: 0x2A1C, system_id: 0x2A23, model_number_string: 0x2A24,
            serial_number_string: 0x2A25, firmware_revision_string: 0x2A26, hardware_revision_string: 0x2A27,
            software_revision_string: 0x2A28, manufacturer_name_string: 0x2A29, current_time: 0x2A2B,
            blood_pressure_measurement: 0x2A35, heart_rate_measurement: 0x2A37, body_sensor_location: 0x2A38,
            heart_rate_control_point: 0x2A39, rsc_measurement: 0x2A53, csc_measurement: 0x2A5B,
            cycling_power_measurement: 0x2A63, elevation: 0x2A6C, pressure: 0x2A6D, temperature: 0x2A6E,
            humidity: 0x2A6F, uv_index: 0x2A76, weight_measurement: 0x2A9D,
        },
        descriptor: {
            'gatt.characteristic_extended_properties': 0x2900, 'gatt.characteristic_user_description': 0x2901,
            'gatt.client_characteristic_configuration': 0x2902, 'gatt.server_characteristic_configuration': 0x2903,
            'gatt.characteristic_presentation_format': 0x2904,
        },
    };

    function uuid(kind, value) {
        if (typeof value === 'number') return short(value);
        const text = String(value);
        if (kFull.test(text)) return text;
        if (Object.hasOwn(kNames[kind], text)) return short(kNames[kind][text]);
        throw new TypeError(`Invalid ${kind} name or UUID: '${text}'`);
    }
    kit.uuid = uuid;

    class BluetoothUUID {
        constructor() { throw new TypeError('Illegal constructor'); }
        static canonicalUUID(alias) { return short(alias); }
        static getService(name) { return uuid('service', name); }
        static getCharacteristic(name) { return uuid('characteristic', name); }
        static getDescriptor(name) { return uuid('descriptor', name); }
    }

    // What no program is let near: input devices, security keys, firmware
    // updates, and what would name the device's owner.
    const kNoService = new Set([short(0x1812), short(0xFFFD), short(0xFFF9), short(0xFDE2),
                                '00001530-1212-efde-1523-785feabcd123', 'f000ffc0-0451-4000-b000-000000000000']);
    const kNoRead = new Set([short(0x2A03), short(0x2A25)]);
    const kNoWrite = new Set([short(0x2A02), short(0x2A03), short(0x2A25), short(0x2902), short(0x2903)]);

    const kProperties = ['broadcast', 'read', 'writeWithoutResponse', 'write', 'notify', 'indicate',
                         'authenticatedSignedWrites', 'extendedProperties', 'reliableWrite', 'writableAuxiliaries'];
    kit.propertyBits = (names) => names.reduce((bits, name) => {
        const at = kProperties.indexOf(name);
        if (at < 0) throw new TypeError('createLoopback: no such property: ' + name);
        return bits | (1 << at);
    }, 0);

    class BluetoothCharacteristicProperties {
        #bits;
        constructor(key, bits) {
            if (key !== construction) throw new TypeError('Illegal constructor');
            this.#bits = bits;
        }
        has(key, name) { return (this.#bits & (1 << kProperties.indexOf(name))) !== 0; }
        get [Symbol.toStringTag]() { return 'BluetoothCharacteristicProperties'; }
    }
    for (const name of kProperties) {
        Object.defineProperty(BluetoothCharacteristicProperties.prototype, name, {
            get() { return this.has(construction, name); }, enumerable: true, configurable: true,
        });
    }

    // ---- attributes ----------------------------------------------------------------

    // `session` is one connection's: {link, live, characteristics}. Everything
    // had from it ends with it.
    function run(session, op, a, b, bytes) {
        if (!session.live) return Promise.reject(fault('NetworkError', 'the GATT server is disconnected'));
        return session.link.run(op, a, b, bytes);
    }

    class BluetoothRemoteGATTDescriptor {
        #characteristic;
        #session;
        #it;
        #value = null;
        constructor(key, characteristic, session, it) {
            if (key !== construction) throw new TypeError('Illegal constructor');
            this.#characteristic = characteristic;
            this.#session = session;
            this.#it = it;
        }
        get characteristic() { return this.#characteristic; }
        get uuid() { return this.#it.uuid; }
        get value() { return this.#value; }
        async readValue() {
            this.#value = kit.viewOf((await run(this.#session, 'read', this.#it.handle, 0, null)).bytes);
            return this.#value;
        }
        async writeValue(value) {
            const bytes = kit.bytesOf(value, 'writeValue');
            if (kNoWrite.has(this.uuid)) throw fault('SecurityError', 'the descriptor may not be written');
            await run(this.#session, 'writeValue', this.#it.handle, 0, bytes);
            this.#value = kit.viewOf(bytes);
        }
        get [Symbol.toStringTag]() { return 'BluetoothRemoteGATTDescriptor'; }
    }

    /** The first of `found`, or all of them, or a NotFoundError. */
    function pick(found, all, what) {
        if (!found.length) throw fault('NotFoundError', 'the device has no such ' + what);
        return all ? found : found[0];
    }

    class BluetoothRemoteGATTCharacteristic extends g.EventTarget {
        #service;
        #session;
        #it;
        #properties;
        #descriptors = null;
        #value = null;
        constructor(key, service, session, it) {
            if (key !== construction) throw new TypeError('Illegal constructor');
            super();
            this.#service = service;
            this.#session = session;
            this.#it = it;
            this.#properties = new BluetoothCharacteristicProperties(construction, it.properties);
            session.characteristics.set(it.handle, this);
        }
        get service() { return this.#service; }
        get uuid() { return this.#it.uuid; }
        get properties() { return this.#properties; }
        get value() { return this.#value; }
        changed(key, bytes) {
            if (key !== construction) throw new TypeError('Illegal invocation');
            this.#value = kit.viewOf(bytes);
            this.dispatchEvent(new g.Event('characteristicvaluechanged', { bubbles: true }));
        }
        async readValue() {
            if (kNoRead.has(this.uuid)) throw fault('SecurityError', 'the characteristic may not be read');
            if (!this.#properties.read) throw fault('NotSupportedError', 'the characteristic cannot be read');
            this.changed(construction, (await run(this.#session, 'read', this.#it.handle, 0, null)).bytes);
            return this.#value;
        }
        async #write(value, how) {
            const bytes = kit.bytesOf(value, 'writeValue');
            if (bytes.length > 512) throw fault('InvalidModificationError', 'a value is at most 512 bytes');
            if (kNoWrite.has(this.uuid)) throw fault('SecurityError', 'the characteristic may not be written');
            const p = this.#properties;
            if (!(how !== 2 && p.write) && !(how !== 1 && p.writeWithoutResponse)) {
                throw fault('NotSupportedError', 'the characteristic cannot be written so');
            }
            await run(this.#session, 'writeValue', this.#it.handle, how, bytes);
            this.#value = kit.viewOf(bytes);
        }
        writeValue(value) { return this.#write(value, 0); }
        writeValueWithResponse(value) { return this.#write(value, 1); }
        writeValueWithoutResponse(value) { return this.#write(value, 2); }
        async startNotifications() {
            if (kNoRead.has(this.uuid)) throw fault('SecurityError', 'the characteristic may not be read');
            if (!this.#properties.notify && !this.#properties.indicate) {
                throw fault('NotSupportedError', 'the characteristic does not notify');
            }
            await run(this.#session, 'subscribe', this.#it.handle, 0, null);
            return this;
        }
        async stopNotifications() {
            await run(this.#session, 'unsubscribe', this.#it.handle, 0, null);
            return this;
        }
        async #find(name, all) {
            const wanted = name === undefined ? null : uuid('descriptor', name);
            if (!this.#session.live) throw fault('NetworkError', 'the GATT server is disconnected');
            if (!this.#descriptors) {
                this.#descriptors = this.#it.descriptors.map((d) =>
                    new BluetoothRemoteGATTDescriptor(construction, this, this.#session, d));
            }
            return pick(this.#descriptors.filter((d) => !wanted || d.uuid === wanted), all, 'descriptor');
        }
        getDescriptor(name) { return this.#find(name === undefined ? 'undefined' : name, false); }
        getDescriptors(name) { return this.#find(name, true); }
        get [Symbol.toStringTag]() { return 'BluetoothRemoteGATTCharacteristic'; }
    }
    kit.handlers(BluetoothRemoteGATTCharacteristic.prototype, ['characteristicvaluechanged']);

    class BluetoothRemoteGATTService extends g.EventTarget {
        #device;
        #session;
        #it;
        #characteristics = null;
        constructor(key, device, session, it) {
            if (key !== construction) throw new TypeError('Illegal constructor');
            super();
            this.#device = device;
            this.#session = session;
            this.#it = it;
        }
        get device() { return this.#device; }
        get uuid() { return this.#it.uuid; }
        get isPrimary() { return this.#it.isPrimary; }
        async #find(name, all) {
            const wanted = name === undefined ? null : uuid('characteristic', name);
            if (!this.#session.live) throw fault('NetworkError', 'the GATT server is disconnected');
            if (!this.#characteristics) {
                this.#characteristics = this.#it.characteristics.map((c) =>
                    new BluetoothRemoteGATTCharacteristic(construction, this, this.#session, c));
            }
            return pick(this.#characteristics.filter((c) => !wanted || c.uuid === wanted), all, 'characteristic');
        }
        getCharacteristic(name) { return this.#find(name === undefined ? 'undefined' : name, false); }
        getCharacteristics(name) { return this.#find(name, true); }
        get [Symbol.toStringTag]() { return 'BluetoothRemoteGATTService'; }
    }

    // ---- a device and its server ------------------------------------------------------

    class BluetoothRemoteGATTServer {
        #device;
        #id;
        #session = null;
        #connecting = null;
        #services = null;    // a promise for the session's
        constructor(key, device, id) {
            if (key !== construction) throw new TypeError('Illegal constructor');
            this.#device = device;
            this.#id = id;
        }
        get device() { return this.#device; }
        get connected() { return this.#session !== null; }

        connect() {
            if (this.#session) return Promise.resolve(this);
            if (!this.#connecting) this.#connecting = this.#connect().finally(() => { this.#connecting = null; });
            return this.#connecting;
        }
        async #connect() {
            if (!kit.isGiven(this.#id)) throw fault('NotAllowedError', 'the device was forgotten');
            kit.permission('bluetooth', 'connect to ' + (this.#device.name || 'a Bluetooth device'));
            const session = { live: true, link: null, characteristics: new Map() };
            session.link = new Link({
                data: (bytes, handle) => {
                    const c = session.characteristics.get(handle);
                    if (c) c.changed(construction, bytes);
                },
                lost: () => this.#end(session),
            });
            await session.link.open('bluetooth', this.#id);
            if (!session.live) throw fault('NetworkError', 'the device has disconnected');
            this.#session = session;
            return this;
        }
        #end(session) {
            if (!session.live) return;
            session.live = false;
            session.link.close();
            if (this.#session !== session) return;
            this.#session = this.#services = null;
            this.#device.dispatchEvent(new g.Event('gattserverdisconnected', { bubbles: true }));
        }
        disconnect() { if (this.#session) this.#end(this.#session); }

        async #find(name, all) {
            const session = this.#session;
            const wanted = name === undefined ? null : uuid('service', name);
            if (!session) throw fault('NetworkError', 'the GATT server is disconnected');
            const kept = kit.gift(this.#id);
            const allowed = new Set((kept && kept.services) || []);
            if (wanted && (kNoService.has(wanted) || !allowed.has(wanted))) {
                throw fault('SecurityError', 'the service was not named in filters or optionalServices of requestDevice');
            }
            if (!this.#services) {
                this.#services = run(session, 'discover', 0, 0, null).then((r) => JSON.parse(r.text).map((s) =>
                    new BluetoothRemoteGATTService(construction, this.#device, session, s)));
                this.#services.catch(() => { this.#services = null; });
            }
            const found = await this.#services;
            return pick(found.filter((s) => s.isPrimary && allowed.has(s.uuid) && !kNoService.has(s.uuid) &&
                                            (!wanted || s.uuid === wanted)), all, 'service');
        }
        getPrimaryService(name) { return this.#find(name === undefined ? 'undefined' : name, false); }
        getPrimaryServices(name) { return this.#find(name, true); }
        get [Symbol.toStringTag]() { return 'BluetoothRemoteGATTServer'; }
    }

    class BluetoothDevice extends g.EventTarget {
        #id;
        #name;
        #gatt;
        constructor(key, id, name) {
            if (key !== construction) throw new TypeError('Illegal constructor');
            super();
            this.#id = id;
            this.#name = name;
            this.#gatt = new BluetoothRemoteGATTServer(construction, this, id);
        }
        get id() { return this.#id; }
        get name() { return this.#name || undefined; }
        get gatt() { return this.#gatt; }
        async forget() {
            this.#gatt.disconnect();
            kit.takeBack(this.#id);
        }
        get [Symbol.toStringTag]() { return 'BluetoothDevice'; }
    }
    kit.handlers(BluetoothDevice.prototype, ['gattserverdisconnected']);

    // ---- choosing ------------------------------------------------------------------------

    function dataFits(bytes, filter) {
        const prefix = filter.dataPrefix ? kit.bytesOf(filter.dataPrefix, 'dataPrefix') : new Uint8Array(0);
        const mask = filter.mask ? kit.bytesOf(filter.mask, 'mask') : prefix.map(() => 0xFF);
        if (mask.length !== prefix.length) throw new TypeError('requestDevice: a mask is as long as its dataPrefix');
        return bytes.length >= prefix.length && prefix.every((b, i) => (b & mask[i]) === (bytes[i] & mask[i]));
    }

    function filterOf(f) {
        const keys = ['services', 'name', 'namePrefix', 'manufacturerData', 'serviceData'];
        if (!f || !keys.some((k) => f[k] !== undefined)) throw new TypeError('requestDevice: a filter is empty');
        for (const k of ['services', 'manufacturerData', 'serviceData']) {
            if (f[k] !== undefined && !f[k].length) throw new TypeError(`requestDevice: a filter's ${k} is empty`);
        }
        if (f.namePrefix === '') throw new TypeError("requestDevice: a filter's namePrefix is empty");
        const services = (f.services || []).map((s) => uuid('service', s));
        if (services.some((s) => kNoService.has(s))) throw fault('SecurityError', 'requestDevice: a service is not for programs');
        const serviceData = (f.serviceData || []).map((d) => ({ uuid: uuid('service', d.service), filter: d }));
        const makers = f.manufacturerData || [];
        for (const d of makers.concat(f.serviceData || [])) dataFits(new Uint8Array(0), d);  // throws on a wrong one
        return {
            services,
            fits(d) {
                if (f.name !== undefined && d.name !== f.name) return false;
                if (f.namePrefix !== undefined && !d.name.startsWith(f.namePrefix)) return false;
                if (!services.every((s) => d.services.includes(s))) return false;
                const has = (entries, key, filter) => entries.some(([k, bytes]) => k === key && dataFits(bytes, filter));
                return makers.every((m) => has(d.manufacturerData, m.companyIdentifier, m)) &&
                       serviceData.every((s) => has(d.serviceData, s.uuid, s.filter));
            },
        };
    }

    const known = new Map();  // device id -> BluetoothDevice
    function deviceOf(id, name) {
        let device = known.get(id);
        if (!device) known.set(id, device = new BluetoothDevice(construction, id, name));
        return device;
    }

    const kScanMs = 60000;

    class Bluetooth extends g.EventTarget {
        constructor(key) {
            if (key !== construction) throw new TypeError('Illegal constructor');
            super();
        }
        getAvailability() { return kit.available(); }
        async getDevices() {
            if (!kit.granted('bluetooth')) return [];
            const out = [];
            for (const id of kit.givenIds()) {
                const kept = kit.gift(id);
                if (kept && kept.services) out.push(deviceOf(id, kept.name));
            }
            return out;
        }
        async requestDevice(options) {
            const o = options || {};
            const all = !!o.acceptAllDevices;
            if (all === (o.filters !== undefined)) {
                throw new TypeError('requestDevice: give filters, or acceptAllDevices: true, and not both');
            }
            if (!all && !o.filters.length) throw new TypeError('requestDevice: filters is empty');
            const filters = (o.filters || []).map(filterOf);
            const without = (o.exclusionFilters || []).map(filterOf);
            const services = new Set(filters.flatMap((f) => f.services));
            for (const s of o.optionalServices || []) services.add(uuid('service', s));
            for (const s of kNoService) services.delete(s);
            kit.permission('bluetooth', 'choose a Bluetooth device');

            const heard = new Map();
            const chosen = await kit.choose('Connect to a Bluetooth device', (update) => {
                const show = (last) => update(Array.from(heard.values()).filter((d) =>
                    (all || filters.some((f) => f.fits(d))) && !without.some((f) => f.fits(d))), last);
                const hear = (d) => {
                    heard.set(d.id, d);
                    show(false);
                };
                let stopped = false;
                let timer = null;
                // The program's own first: the radio is not used when one of
                // them is the choice already.
                kit.list('bluetooth').then((own) => {
                    own.forEach(hear);
                    if (stopped) return;
                    timer = g.setTimeout(() => {
                        kit.stopScan();
                        show(true);
                    }, kScanMs);
                    kit.scan(hear).catch(() => show(true));
                });
                return () => {
                    stopped = true;
                    if (timer === null) return;
                    g.clearTimeout(timer);
                    kit.stopScan();
                };
            });
            if (!chosen) throw fault('NotFoundError', 'no device was chosen');
            kit.give(chosen, { name: chosen.name, services: Array.from(services) });
            return deviceOf(chosen.id, chosen.name);
        }
        get [Symbol.toStringTag]() { return 'Bluetooth'; }
    }

    kit.onNavigator('bluetooth', new Bluetooth(construction));
    Object.assign(g, {
        Bluetooth, BluetoothUUID, BluetoothDevice, BluetoothRemoteGATTServer, BluetoothRemoteGATTService,
        BluetoothRemoteGATTCharacteristic, BluetoothRemoteGATTDescriptor, BluetoothCharacteristicProperties,
    });
})();
