// Serial ports and HID devices over loopbacks: choosing, streams, signals,
// reports, hot-plug, and what is refused.
const until = (pred, ms = 15000) => {
    const end = Date.now() + ms;
    while (!pred() && Date.now() < end) { advanceTime(16); wallSleep(2); }
    return pred();
};
const settle = (promise, what) => {
    let out = null;
    promise.then((value) => { out = { value }; }, (error) => { out = { error }; });
    assert(until(() => out), what + ' settles');
    return out;
};
const get = (promise, what) => {
    const r = settle(promise, what);
    assert(!('error' in r), what + ': ' + (r.error && r.error.name + ' ' + r.error.message));
    return r.value;
};
const refused = (promise, name, what) => {
    const r = settle(promise, what);
    assert(r.error && r.error.name === name, what + ' is a ' + name + ', got ' +
           (r.error ? r.error.name + ' ' + r.error.message : 'success'));
};
const same = (bytes, expected, what) =>
    assert(Array.from(bytes).join() === expected.join(), what + ': ' + Array.from(bytes).join());

// ---- choosing a port
const echo = bro.devices.createLoopback({ type: 'serial', name: 'Echo', vendorId: 0x1234, productId: 0x5678 });
refused(navigator.serial.requestPort(), 'NotFoundError', 'no answer');
bro.devices.setPicked('Echo');
refused(navigator.serial.requestPort({ filters: [{ usbVendorId: 1 }] }), 'NotFoundError', 'one that is filtered out');
refused(navigator.serial.requestPort({ filters: [{ usbProductId: 1 }] }), 'TypeError', 'a product with no vendor');
assert(!get(navigator.serial.getPorts(), 'getPorts').some((p) => p.getInfo().usbVendorId === 0x1234), 'not given yet');
bro.devices.setPicked('Echo');
const port = get(navigator.serial.requestPort({ filters: [{ usbVendorId: 0x1234 }] }), 'requestPort');
assert(port instanceof SerialPort && port.getInfo().usbProductId === 0x5678, 'the port');
assert(get(navigator.serial.getPorts(), 'getPorts').includes(port), 'the same object');

// ---- its streams
assert(port.readable === null && port.writable === null, 'no streams while closed');
refused(port.open({ baudRate: 0 }), 'TypeError', 'no speed');
refused(port.close(), 'InvalidStateError', 'closing a closed port');
get(port.open({ baudRate: 115200 }), 'open');
refused(port.open({ baudRate: 9600 }), 'InvalidStateError', 'opening twice');
let reader = port.readable.getReader();
let writer = port.writable.getWriter();
const readBytes = (count) => {
    const got = [];
    while (got.length < count) for (const b of get(reader.read(), 'read').value) got.push(b);
    return got;
};
get(writer.write(Uint8Array.of(1, 2, 3)), 'write');
same(readBytes(3), [1, 2, 3], 'the echo');
echo.send([9, 8]);
echo.send([7]);
same(readBytes(3), [9, 8, 7], 'from the device');

const big = new Uint8Array(1 << 20).map((_, i) => (i * 7) & 255);
const sent = writer.write(big);
const back = readBytes(big.length);
get(sent, 'a megabyte');
assert(back.every((b, i) => b === big[i]), 'whole and in order');

// ---- signals
let signals = null;
echo.addEventListener('signals', (e) => { signals = e.signals; });
get(port.setSignals({ requestToSend: false, dataTerminalReady: true }), 'setSignals');
assert(until(() => signals) && !signals.requestToSend && signals.dataTerminalReady, 'the device sees them');
let lines = get(port.getSignals(), 'getSignals');
assert(!lines.clearToSend && lines.dataSetReady, 'wired to itself');
echo.setSignals({ ringIndicator: true });
lines = get(port.getSignals(), 'getSignals');
assert(lines.ringIndicator && !lines.dataSetReady, 'the device sets them');

// ---- closing, and again
refused(port.close(), 'TypeError', 'a locked stream');
reader.releaseLock();
writer.releaseLock();
get(port.close(), 'close');
assert(port.readable === null, 'no stream after');
get(port.open({ baudRate: 9600 }), 'open again');

// ---- pulled out while it is read
let gone = null;
let returned = false;
navigator.serial.addEventListener('disconnect', (e) => { gone = e.target; });
port.addEventListener('connect', () => { returned = true; });
reader = port.readable.getReader();
const waiting = reader.read();
echo.unplug();
refused(waiting, 'NetworkError', 'a read with no device');
assert(until(() => gone === port) && !port.connected, 'disconnect');
reader.releaseLock();
assert(port.readable === null, 'no more streams');
get(port.close(), 'close without a device');
refused(port.open({ baudRate: 9600 }), 'NetworkError', 'open without a device');
echo.plug();
assert(until(() => returned) && port.connected, 'connect');
get(port.open({ baudRate: 9600 }), 'open once it is back');
get(port.forget(), 'forget');
assert(!get(navigator.serial.getPorts(), 'getPorts').includes(port), 'forgotten');
echo.remove();

// ---- a HID device: report 1 of two bytes each way, feature report 2 of one
const kDescriptor = Uint8Array.of(
    0x06, 0x00, 0xFF, 0x09, 0x01, 0xA1, 0x01,              // vendor page FF00, usage 1, application
    0x15, 0x00, 0x26, 0xFF, 0x00, 0x75, 0x08,              // 0 to 255, eight bits
    0x85, 0x01, 0x95, 0x02, 0x09, 0x02, 0x81, 0x02,        // id 1: two in
    0x09, 0x03, 0x91, 0x02,                                // and two out
    0x85, 0x02, 0x95, 0x01, 0x09, 0x04, 0xB1, 0x02,        // id 2: one feature
    0xC0);
const pad = bro.devices.createLoopback({ type: 'hid', name: 'Pad', vendorId: 7, productId: 8, reportDescriptor: kDescriptor });
bro.devices.setPicked(null);
assert(get(navigator.hid.requestDevice({ filters: [] }), 'cancelled').length === 0, 'none when cancelled');
bro.devices.setPicked('Pad');
const [hid] = get(navigator.hid.requestDevice({ filters: [{ usagePage: 0xFF00 }] }), 'requestDevice');
assert(hid instanceof HIDDevice && hid.productName === 'Pad' && hid.vendorId === 7, 'the device');
const top = hid.collections[0];
assert(top.usagePage === 0xFF00 && top.usage === 1 && top.type === 1, 'its collection');
const input = top.inputReports[0];
assert(input.reportId === 1 && input.items[0].reportSize === 8 && input.items[0].reportCount === 2 &&
       input.items[0].logicalMaximum === 255 && input.items[0].usages[0] === 0xFF000002, JSON.stringify(input));
assert(top.outputReports[0].reportId === 1 && top.featureReports[0].reportId === 2, 'its other reports');

refused(hid.sendReport(1, new Uint8Array(2)), 'InvalidStateError', 'not open');
get(hid.open(), 'open');
const reports = [];
hid.oninputreport = (e) => reports.push([e.reportId, ...new Uint8Array(e.data.buffer, e.data.byteOffset, e.data.byteLength)]);
get(hid.sendReport(1, Uint8Array.of(5, 6)), 'sendReport');
assert(until(() => reports.length === 1), 'the echo');
same(reports[0], [1, 5, 6], 'the report');
pad.send([3, 4], 1);
assert(until(() => reports.length === 2), 'from the device');
same(reports[1], [1, 3, 4], 'the report');
refused(hid.sendReport(9, new Uint8Array(1)), 'NotAllowedError', 'a report it does not have');
get(hid.sendFeatureReport(2, Uint8Array.of(42)), 'sendFeatureReport');
const feature = get(hid.receiveFeatureReport(2), 'receiveFeatureReport');
same([feature.getUint8(0), feature.getUint8(1)], [2, 42], 'the feature report');

let left = null;
navigator.hid.ondisconnect = (e) => { left = e.device; };
pad.unplug();
assert(until(() => left === hid) && !hid.opened, 'unplugged');

// ---- a keyboard is the user's own
const keys = bro.devices.createLoopback({
    type: 'hid', name: 'Keys', reportDescriptor: Uint8Array.of(0x05, 0x01, 0x09, 0x06, 0xA1, 0x01, 0x05, 0x07, 0x19, 0x00,
        0x29, 0x65, 0x75, 0x08, 0x95, 0x06, 0x81, 0x00, 0xC0),
});
bro.devices.setPicked('Keys');
assert(get(navigator.hid.requestDevice({ filters: [] }), 'a keyboard').length === 0, 'is not to be had');
keys.remove();
pad.remove();
console.log('PASS');
