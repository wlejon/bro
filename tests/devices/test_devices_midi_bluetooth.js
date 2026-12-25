// MIDI ports and a GATT server over loopbacks. The radio is not used: a
// loopback that is the choice is found before a scan would begin.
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
const throws = (fn, name, what) => {
    let error = null;
    try { fn(); } catch (e) { error = e; }
    assert(error && error.name === name, what + ' is a ' + name + ', got ' + (error ? error.name : 'success'));
};

// ---- MIDI
const synth = bro.devices.createLoopback({ type: 'midi', name: 'Synth' });
const midi = get(navigator.requestMIDIAccess(), 'requestMIDIAccess');
const named = (map, name) => Array.from(map.values()).find((p) => p.name === name);
const input = named(midi.inputs, 'Synth');
const output = named(midi.outputs, 'Synth');
assert(input instanceof MIDIInput && output instanceof MIDIOutput && midi.inputs.get(input.id) === input, 'its ports');
assert(input.type === 'input' && input.state === 'connected' && input.connection === 'closed', 'as they start');

const heard = [];
input.onmidimessage = (e) => heard.push({ data: Array.from(e.data), at: e.timeStamp });
assert(until(() => input.connection === 'open'), 'listening opens it');
output.send([0x90, 60, 100, 0x80, 60, 0]);
assert(until(() => heard.length === 2), 'both messages');
assert(heard[0].data.join() === '144,60,100' && heard[1].data.join() === '128,60,0', JSON.stringify(heard));
assert(Math.abs(performance.now() - heard[1].at) < 5000, 'their time');
synth.send([0xB0, 1, 2, 0xF8]);
assert(until(() => heard.length === 4) && heard[3].data.join() === '248', 'from the device');

throws(() => output.send([60, 100]), 'TypeError', 'no status byte');
throws(() => output.send([0x90, 60]), 'TypeError', 'half a message');
throws(() => output.send([0xF0, 1, 0xF7]), 'InvalidAccessError', 'system exclusive without asking');

// What is sent for later is not sent once it is cleared.
heard.length = 0;
assert(until(() => output.connection === 'open'), 'sending opens it');
output.send([0x90, 1, 1], performance.now() + 3600e3);
output.clear();
output.send([0x90, 2, 2]);
assert(until(() => heard.length) && heard[0].data[1] === 2, 'cleared');

const states = [];
midi.onstatechange = (e) => { if (e.port === input) states.push(input.state + ' ' + input.connection); };
synth.unplug();
assert(until(() => input.state === 'disconnected' && output.state === 'disconnected'), 'unplugged');
throws(() => output.send([0xF8]), 'InvalidStateError', 'sending to nothing');
synth.plug();
assert(until(() => input.connection === 'open'), 'back, and open again');
assert(states[0] === 'disconnected pending' && states[states.length - 1] === 'connected open', states.join());
const all = get(navigator.requestMIDIAccess({ sysex: true }), 'with sysex');
const exclusive = [];
named(all.inputs, 'Synth').onmidimessage = (e) => exclusive.push(Array.from(e.data).join());
heard.length = 0;
assert(until(() => named(all.inputs, 'Synth').connection === 'open'), 'open for both');
named(all.outputs, 'Synth').send([0xF0, 1, 2, 3, 0xF7, 0xFA]);
assert(until(() => exclusive.length === 2) && exclusive[0] === '240,1,2,3,247', exclusive.join(' | '));
assert(heard.length === 1 && heard[0].data[0] === 0xFA, 'kept from the one that did not ask');
synth.remove();

// ---- Bluetooth
const strap = bro.devices.createLoopback({
    type: 'bluetooth', name: 'Strap',
    services: [{
        uuid: 'heart_rate',
        characteristics: [
            { uuid: 'heart_rate_measurement', properties: ['notify'],
              descriptors: [{ uuid: 0x2901, value: Uint8Array.of(104, 105) }] },
            { uuid: 'body_sensor_location', properties: ['read'], value: Uint8Array.of(1) },
            { uuid: 'heart_rate_control_point', properties: ['write'] },
        ],
    }, { uuid: 'battery_service', characteristics: [{ uuid: 'battery_level', value: Uint8Array.of(80) }] }],
});
assert(BluetoothUUID.getService('heart_rate') === '0000180d-0000-1000-8000-00805f9b34fb', 'a name');
assert(get(navigator.bluetooth.getAvailability(), 'getAvailability') === true, 'with a device there');
refused(navigator.bluetooth.requestDevice(), 'TypeError', 'no filters');
refused(navigator.bluetooth.requestDevice({ filters: [{ services: [0x1812] }] }), 'SecurityError', 'input devices');
bro.devices.setPicked(null);
refused(navigator.bluetooth.requestDevice({ acceptAllDevices: true }), 'NotFoundError', 'cancelled');
bro.devices.setPicked('Strap');
const device = get(navigator.bluetooth.requestDevice({ filters: [{ services: ['heart_rate'], namePrefix: 'St' }] }),
                   'requestDevice');
assert(device.name === 'Strap' && !device.gatt.connected, 'the device');
refused(device.gatt.getPrimaryService('heart_rate'), 'NetworkError', 'before connect');
const server = get(device.gatt.connect(), 'connect');
assert(server === device.gatt && server.connected, 'connected');
refused(server.getPrimaryService('battery_service'), 'SecurityError', 'a service that was not named');
const service = get(server.getPrimaryService('heart_rate'), 'getPrimaryService');
assert(get(server.getPrimaryServices(), 'getPrimaryServices').length === 1, 'only what was named');
refused(service.getCharacteristic('battery_level'), 'NotFoundError', 'not in it');

const place = get(service.getCharacteristic('body_sensor_location'), 'getCharacteristic');
assert(place.properties.read && !place.properties.write, 'its properties');
assert(get(place.readValue(), 'readValue').getUint8(0) === 1 && place.value.getUint8(0) === 1, 'its value');
refused(place.writeValue(Uint8Array.of(2)), 'NotSupportedError', 'it is not written');

const rate = get(service.getCharacteristic(0x2A37), 'by number');
const note = get(rate.getDescriptor('gatt.characteristic_user_description'), 'getDescriptor');
assert(get(note.readValue(), 'a descriptor').getUint8(1) === 105, 'its value');
const rates = [];
rate.oncharacteristicvaluechanged = (e) => rates.push(e.target.value.getUint8(1));
assert(strap.send([0, 60], 'heart_rate_measurement') === false, 'nobody subscribed');
get(rate.startNotifications(), 'startNotifications');
assert(strap.send([0, 72], 'heart_rate_measurement') === true, 'somebody did');
assert(until(() => rates.length) && rates.join() === '72', rates.join());
get(rate.stopNotifications(), 'stopNotifications');
assert(strap.send([0, 90], 'heart_rate_measurement') === false, 'no longer');

let written = null;
strap.addEventListener('write', (e) => { written = e; });
const control = get(service.getCharacteristic('heart_rate_control_point'), 'the control point');
get(control.writeValueWithResponse(Uint8Array.of(1)), 'write');
assert(until(() => written) && written.data[0] === 1 && written.characteristic === control.uuid, 'the device has it');

let ended = 0;
device.addEventListener('gattserverdisconnected', () => ended++);
strap.unplug();
assert(until(() => ended) && !server.connected, 'out of reach');
refused(place.readValue(), 'NetworkError', 'after it');
strap.plug();
get(server.connect(), 'connect again');
server.disconnect();
assert(ended === 2 && !server.connected, 'by the program');
assert(get(navigator.bluetooth.getDevices(), 'getDevices').includes(device), 'still given');
get(device.forget(), 'forget');
assert(!get(navigator.bluetooth.getDevices(), 'getDevices').includes(device), 'forgotten');
refused(server.connect(), 'NotAllowedError', 'a forgotten device');
strap.remove();
console.log('PASS');
