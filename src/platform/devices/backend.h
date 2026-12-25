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

/// The messages in `bytes`, each from its status byte up to the next one.
/// Real-time bytes inside a system exclusive message stand on their own.
template <typename Each>
void eachMidiMessage(const Bytes& bytes, Each each) {
    Bytes message;
    for (const uint8_t b : bytes) {
        if (b >= 0xF8) {
            each(Bytes{b});
            continue;
        }
        if (b >= 0x80 && b != 0xF7 && !message.empty()) {
            each(std::move(message));
            message = Bytes();
        }
        message.push_back(b);
        // Whole: handed on now, before a clock tick that comes after it.
        const uint8_t status = message[0];
        const bool twoBytes = (status >= 0xC0 && status < 0xE0) || status == 0xF1 || status == 0xF3;
        const size_t length = status < 0x80 || status == 0xF0 ? 0
                              : status == 0xF6 ? 1 : twoBytes ? 2 : 3;
        if (length != 0 ? message.size() == length : status == 0xF0 && b == 0xF7) {
            each(std::move(message));
            message = Bytes();
        }
    }
    if (!message.empty()) each(std::move(message));
}

}  // namespace bro::platform::devices
