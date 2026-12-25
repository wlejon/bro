#pragma once

// A device a program makes (bro.devices.createLoopback): the Hub lists, opens
// and unplugs it as it does the system's, so everything above a backend runs
// with no hardware. What is done to it is told to the program, which can
// answer as the device; with `echo` it answers itself.

#include "platform/devices/backend.h"

#include <atomic>
#include <map>
#include <mutex>

namespace bro::platform::devices {

class Loopback : public std::enable_shared_from_this<Loopback> {
public:
    using Tell = std::function<void(const char* what, Packet packet)>;

    Loopback(uint32_t number, uint64_t client, LoopbackSetup setup, Tell tell);

    const std::vector<DeviceInfo>& devices() const { return devices_; }  // one for each kind
    uint64_t client() const { return client_; }

    std::unique_ptr<Link> open(const DeviceInfo& device, const SinkPtr& sink, Failure& why);
    bool send(uint32_t a, const Bytes& bytes);
    void setSignals(uint32_t signals);
    bool plugged() const { return plugged_; }
    void plug(bool in);  // out: everything that has it open loses it

private:
    friend class LoopbackLink;

    std::vector<SinkPtr> listeners(Kind kind, uint32_t characteristic = 0);

    const uint64_t client_;
    const LoopbackSetup setup_;
    const Tell tell_;
    std::vector<DeviceInfo> devices_;
    std::atomic<bool> plugged_{true};

    std::mutex mu_;  // what follows
    std::vector<class LoopbackLink*> links_;
    std::map<uint32_t, Bytes> values_;    // characteristics and descriptors, by handle
    std::map<uint32_t, Bytes> features_;  // by report id
    uint32_t signals_ = 0;
    bool signalsSet_ = false;
};

}  // namespace bro::platform::devices
