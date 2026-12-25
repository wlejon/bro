/**
 * =============================================================================
 * Devices API Reference - Web Serial, WebHID, Web MIDI, Web Bluetooth, bro.devices
 * =============================================================================
 *
 * Hardware, by the web's own names: navigator.serial, navigator.hid,
 * navigator.requestMIDIAccess() and navigator.bluetooth. bro.devices makes a
 * device in the program itself, so all of it runs with nothing plugged in.
 * Nothing here blocks a frame: each open device has a thread of its own.
 *
 * PERMISSIONS (docs/apps.md): `serial`, `hid`, `midi` and `bluetooth`, asked of
 * the user on first use. MIDI needs no more. Of the others a program sees only
 * the devices the user chose, in a picker that requestPort() and
 * requestDevice() open; getPorts() and getDevices() are those, in later runs
 * too, until forget(). Taking a permission back closes what is open.
 *
 * WHERE
 *   - Windows: serial, HID, MIDI and Bluetooth LE.
 *   - Linux: serial and HID by /dev (the user must be let open the device: the
 *     `dialout` group, a udev rule for hidraw), MIDI by the ALSA sequencer,
 *     Bluetooth LE by BlueZ. A build without ALSA or D-Bus has no MIDI or
 *     Bluetooth.
 *   - macOS: all four. Bluetooth needs NSBluetoothAlwaysUsageDescription in the
 *     program's Info.plist; without it there is no Bluetooth.
 *   - The main page and its frames, not Workers.
 *
 * FAILURES reject with a DOMException: NotAllowedError without the permission,
 * NotFoundError when no device was chosen, InvalidStateError when it is not
 * open (or already is), NetworkError when the device failed or went away.
 *
 * @example
 * // Lines from a board.
 * const port = await navigator.serial.requestPort({ filters: [{ usbVendorId: 0x2341 }] });
 * await port.open({ baudRate: 115200 });
 * const reader = port.readable.getReader();
 * const text = new TextDecoder();
 * for (;;) {
 *     const { value, done } = await reader.read();
 *     if (done) break;
 *     console.log(text.decode(value, { stream: true }));
 * }
 *
 * @example
 * // The notes of every keyboard, those plugged in later too.
 * const midi = await navigator.requestMIDIAccess();
 * const listen = (port) => { if (port.type === 'input') port.onmidimessage = (e) => note(e.data); };
 * midi.inputs.forEach(listen);
 * midi.onstatechange = (e) => { if (e.port.state === 'connected') listen(e.port); };
 *
 * @example
 * // A heart rate.
 * const device = await navigator.bluetooth.requestDevice({ filters: [{ services: ['heart_rate'] }] });
 * const server = await device.gatt.connect();
 * const rate = await (await server.getPrimaryService('heart_rate')).getCharacteristic('heart_rate_measurement');
 * rate.oncharacteristicvaluechanged = () => console.log(rate.value.getUint8(1));
 * await rate.startNotifications();
 */

// ---- Web Serial -------------------------------------------------------------

/** navigator.serial. `connect` and `disconnect` come for the ports the app has; event.target is the port. */
class Serial extends EventTarget {
    /** @returns {Promise<SerialPort[]>} The ports the user gave the app that are there now. */
    async getPorts() {}
    /**
     * Have the user choose a port.
     * @param {{filters?: {usbVendorId?: number, usbProductId?: number}[]}} [options]
     *   A filter by bluetoothServiceClassId is taken and fits nothing.
     * @returns {Promise<SerialPort>}
     */
    async requestPort(options) {}
}

class SerialPort extends EventTarget {
    /** Whether it is plugged in. @type {boolean} */
    get connected() {}
    /** @returns {{usbVendorId?: number, usbProductId?: number}} */
    getInfo() {}
    /**
     * @param {object} options
     * @param {number} options.baudRate   any the port can make
     * @param {7|8} [options.dataBits=8]
     * @param {1|2} [options.stopBits=1]
     * @param {'none'|'even'|'odd'} [options.parity='none']
     * @param {number} [options.bufferSize=255]  at least 256 KiB is held for a program that does not read
     * @param {'none'|'hardware'} [options.flowControl='none']
     */
    async open(options) {}
    /**
     * Uint8Array chunks; null when the port is not open. A BreakError,
     * FramingError, ParityError or BufferOverrunError ends the stream and the
     * next `readable` is a new one; after a NetworkError there is none. It has
     * default readers only, no `mode: 'byob'`.
     * @type {ReadableStream|null}
     */
    get readable() {}
    /** Takes an ArrayBuffer or a view. close() waits for it to be sent, abort() drops it. @type {WritableStream|null} */
    get writable() {}
    /** @param {{dataTerminalReady?: boolean, requestToSend?: boolean, break?: boolean}} signals */
    async setSignals(signals) {}
    /** @returns {Promise<{dataCarrierDetect: boolean, clearToSend: boolean, ringIndicator: boolean, dataSetReady: boolean}>} */
    async getSignals() {}
    /** A TypeError while a reader or a writer holds a stream: release it first. */
    async close() {}
    /** Give the port back: getPorts() no longer has it. */
    async forget() {}
}

// ---- WebHID -----------------------------------------------------------------

/**
 * navigator.hid. Keyboards, mice, system controls and security keys are never
 * shown. `connect` and `disconnect` are HIDConnectionEvents, with `device`.
 */
class HID extends EventTarget {
    /** @returns {Promise<HIDDevice[]>} */
    async getDevices() {}
    /**
     * Have the user choose a device. A device with several interfaces comes as
     * one HIDDevice for each; none when the user chose nothing.
     * @param {{filters: {vendorId?: number, productId?: number, usagePage?: number, usage?: number}[],
     *          exclusionFilters?: object[]}} options
     * @returns {Promise<HIDDevice[]>}
     */
    async requestDevice(options) {}
}

/** `inputreport` is a HIDInputReportEvent: device, reportId, data (a DataView, without the id). */
class HIDDevice extends EventTarget {
    /** @type {boolean} */
    get opened() {}
    get vendorId() {}
    get productId() {}
    get productName() {}
    /**
     * What its report descriptor says: usagePage, usage, type, children,
     * inputReports, outputReports, featureReports. Windows does not hand out the
     * descriptor, so there the reports' items lack the padding between them.
     * @type {object[]}
     */
    get collections() {}
    async open() {}
    async close() {}
    async forget() {}
    /** @param {number} reportId 0 for a device that numbers none. @param {BufferSource} data */
    async sendReport(reportId, data) {}
    async sendFeatureReport(reportId, data) {}
    /** @returns {Promise<DataView>} The report, its id first when it has one. */
    async receiveFeatureReport(reportId) {}
}

// ---- Web MIDI ---------------------------------------------------------------

/**
 * navigator.requestMIDIAccess(options)
 * @param {{sysex?: boolean}} [options]  system exclusive messages, in and out, need `sysex: true`
 * @returns {Promise<MIDIAccess>}
 */
async function requestMIDIAccess(options) {}

/** `statechange` is a MIDIConnectionEvent, with the `port` that came, went, opened or closed. */
class MIDIAccess extends EventTarget {
    /** @type {Map<string, MIDIInput>} */
    get inputs() {}
    /** @type {Map<string, MIDIOutput>} */
    get outputs() {}
    /** @type {boolean} */
    get sysexEnabled() {}
}

class MIDIPort extends EventTarget {
    get id() {}
    get name() {}
    get manufacturer() {}
    get version() {}
    /** @type {'input'|'output'} */
    get type() {}
    /** @type {'connected'|'disconnected'} */
    get state() {}
    /** 'pending' is an open port that was unplugged: it opens when it is back. @type {'open'|'closed'|'pending'} */
    get connection() {}
    async open() {}
    async close() {}
}

/** Listening for `midimessage` opens it. The event has `data`, one message, and its `timeStamp`. */
class MIDIInput extends MIDIPort {}

class MIDIOutput extends MIDIPort {
    /**
     * One or more whole messages, now or at `timestamp` (performance.now()'s
     * clock). Opens the port.
     * @param {number[]|Uint8Array} data
     * @param {number} [timestamp]
     */
    send(data, timestamp) {}
    /** Drop what waits for its time. */
    clear() {}
}

// ---- Web Bluetooth ----------------------------------------------------------

/** navigator.bluetooth: low-energy devices and their GATT servers. */
class Bluetooth extends EventTarget {
    /** @returns {Promise<boolean>} */
    async getAvailability() {}
    /** @returns {Promise<BluetoothDevice[]>} Those the user gave the app, near or not. */
    async getDevices() {}
    /**
     * Have the user choose a device. A program reaches only the services it
     * names here, by name, number or uuid.
     * @param {object} options
     * @param {{services?: Array, name?: string, namePrefix?: string,
     *          manufacturerData?: {companyIdentifier: number, dataPrefix?: BufferSource, mask?: BufferSource}[],
     *          serviceData?: object[]}[]} [options.filters]
     * @param {object[]} [options.exclusionFilters]
     * @param {Array<string|number>} [options.optionalServices]
     * @param {boolean} [options.acceptAllDevices]  instead of filters
     * @returns {Promise<BluetoothDevice>}
     */
    async requestDevice(options) {}
}

/** `gattserverdisconnected` comes when the connection ends, whoever ended it. */
class BluetoothDevice extends EventTarget {
    /** The system's name for it: on Windows and Linux it holds the device's address. */
    get id() {}
    get name() {}
    /** @type {BluetoothRemoteGATTServer} */
    get gatt() {}
    async forget() {}
}

class BluetoothRemoteGATTServer {
    get device() {}
    get connected() {}
    /** @returns {Promise<BluetoothRemoteGATTServer>} */
    async connect() {}
    disconnect() {}
    async getPrimaryService(service) {}
    async getPrimaryServices(service) {}
}

/** Services, characteristics and descriptors end with their connection: get them again after connect(). */
class BluetoothRemoteGATTService extends EventTarget {
    get device() {}
    get uuid() {}
    get isPrimary() {}
    async getCharacteristic(characteristic) {}
    async getCharacteristics(characteristic) {}
}

/** `characteristicvaluechanged` comes with a notification and with a read. It does not bubble to the service. */
class BluetoothRemoteGATTCharacteristic extends EventTarget {
    get service() {}
    get uuid() {}
    /** broadcast, read, writeWithoutResponse, write, notify, indicate, and the others: booleans. */
    get properties() {}
    /** The last value read or notified. @type {DataView|null} */
    get value() {}
    async readValue() {}
    async writeValue(value) {}
    async writeValueWithResponse(value) {}
    async writeValueWithoutResponse(value) {}
    async startNotifications() {}
    async stopNotifications() {}
    async getDescriptor(descriptor) {}
    async getDescriptors(descriptor) {}
}

class BluetoothRemoteGATTDescriptor {
    get characteristic() {}
    get uuid() {}
    get value() {}
    async readValue() {}
    async writeValue(value) {}
}

// ---- bro.devices ------------------------------------------------------------

const devices = {
    /**
     * A device this program makes and only it sees. It is listed, chosen and
     * opened as any other, with the same permission, and is gone with the page.
     *
     * With `echo` (as it is unless false) what is written comes back: a serial
     * port's bytes, a HID output report as an input report, a MIDI output's
     * messages at the input, a characteristic's value as a notification. A
     * serial loopback is wired to itself: RTS to CTS, DTR to DSR and DCD.
     *
     * @param {object} options
     * @param {'serial'|'hid'|'midi'|'bluetooth'} options.type
     * @param {string} [options.name='Loopback']
     * @param {number} [options.vendorId]
     * @param {number} [options.productId]
     * @param {boolean} [options.echo=true]
     * @param {BufferSource} [options.reportDescriptor]  a HID device's
     * @param {{uuid: string|number, characteristics: {uuid: string|number, properties?: string[],
     *          value?: BufferSource, descriptors?: object[]}[]}[]} [options.services]  a Bluetooth device's
     * @returns {DeviceLoopback}
     * @example
     * const board = bro.devices.createLoopback({ type: 'serial', name: 'Board', echo: false });
     * board.addEventListener('write', (e) => board.send(answerTo(e.data)));
     */
    createLoopback(options) {},
    /**
     * Headless only: what the user chooses the next time a program asks, by the
     * device's name or id; null for nothing. Each call answers one question, in
     * order; with no answer left, nothing is chosen.
     * @param {string|null} answer
     */
    setPicked(answer) {},
};

/**
 * What is done to it comes as events: `open`, `close`, `write` (data, and a
 * characteristic's uuid), `signals` (signals), `outputreport` and
 * `featurereport` (reportId, data), `midimessage` (data), `subscribe` and
 * `unsubscribe` (characteristic).
 */
class DeviceLoopback extends EventTarget {
    get id() {}
    get name() {}
    get type() {}
    get plugged() {}
    /**
     * Bytes from the device.
     * @param {BufferSource|number[]} data
     * @param {number|string} [from]  the report's id, or the characteristic's uuid
     * @returns {boolean} Whether anything had it open, or was subscribed.
     */
    send(data, from) {}
    /** A serial port's: clearToSend, dataSetReady, dataCarrierDetect, ringIndicator. */
    setSignals(signals) {}
    /** Pull it out: what has it open loses it, and `disconnect` follows. */
    unplug() {}
    plug() {}
    /** Unplug it for good. */
    remove() {}
}
