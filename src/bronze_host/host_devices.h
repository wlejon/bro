#pragma once

// navigator.serial, navigator.hid, navigator.requestMIDIAccess,
// navigator.bluetooth and bro.devices (js/devices*.js) over the process's
// devices (platform/devices/devices.h). The scripts hold what the standards
// say; this gives them the Hub's calls, its events once a frame, the app's
// permission, and which devices the user has given the app.

namespace bro::bronze_host {

void installDevicesModule();

}  // namespace bro::bronze_host
