#pragma once

// What each system provides to the Hub (devices.h). The Hub calls all of these
// on threads of its own.

#include "platform/devices/devices.h"

#include <cstdio>
#include <functional>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace bro::platform::devices {

std::vector<DeviceInfo> listSerial();
std::vector<DeviceInfo> listHid();
std::vector<DeviceInfo> listMidi(bool outputs);

std::unique_ptr<Link> openSerial(const DeviceInfo& device, const OpenOptions& options, const SinkPtr& sink,
                                 Failure& why);
std::unique_ptr<Link> openHid(const DeviceInfo& device, const SinkPtr& sink, Failure& why);
std::unique_ptr<Link> openMidi(const DeviceInfo& device, const SinkPtr& sink, Failure& why);
/// `id` is a found device's.
std::unique_ptr<Link> openBluetooth(const std::string& id, const SinkPtr& sink, Failure& why);

bool bluetoothPresent();
/// Destroying it ends the scan.
class Scan {
public:
    virtual ~Scan() = default;
};
/// Low-energy devices as they are heard, each as often as it is heard anew.
std::unique_ptr<Scan> scanBluetooth(std::function<void(DeviceInfo)> found, Failure& why);

/// Calls `changed`, on any thread, when a device came or went. Destroying it
/// ends that.
class Watch {
public:
    virtual ~Watch() = default;
};
std::unique_ptr<Watch> watchDevices(std::function<void()> changed);

inline Failure networkError(std::string message) { return {"NetworkError", std::move(message)}; }
inline Reply failed(std::string name, std::string message) {
    Reply r;
    r.failure = {std::move(name), std::move(message)};
    return r;
}
inline Reply unsupported() { return failed("NotSupportedError", "the device does not do that"); }

inline std::string hex(uint64_t value, int digits) {
    char buf[24];
    std::snprintf(buf, sizeof(buf), "%0*llx", digits, static_cast<unsigned long long>(value));
    return buf;
}

/// How many bytes a message with this status byte has; 0 for a system
/// exclusive one, which ends where F7 says.
inline size_t midiLength(uint8_t status) {
    switch (status & 0xF0) {
        case 0xC0:
        case 0xD0: return 2;
        case 0xF0: break;
        default: return 3;
    }
    switch (status) {
        case 0xF0: return 0;
        case 0xF1:
        case 0xF3: return 2;
        case 0xF2: return 3;
        default: return 1;
    }
}

/// The messages in `bytes`, each as soon as it is whole. A real-time byte
/// stands on its own, also inside another message, and data without a status
/// byte has that of the channel message before it.
template <typename Each>
void eachMidiMessage(const Bytes& bytes, Each each) {
    Bytes message;
    uint8_t running = 0;
    const auto done = [&] {
        each(std::move(message));
        message = Bytes();
    };
    for (const uint8_t b : bytes) {
        if (b >= 0xF8) {
            each(Bytes{b});
            continue;
        }
        if (b >= 0x80 && b != 0xF7) {
            if (!message.empty()) done();
            running = b < 0xF0 ? b : 0;
        } else if (b < 0x80 && message.empty() && running) {
            message.push_back(running);
        }
        message.push_back(b);
        const size_t whole = midiLength(message.front());
        if (whole ? message.size() >= whole : b == 0xF7) done();
    }
    if (!message.empty()) done();
}

}  // namespace bro::platform::devices
