#pragma once

// A MessagePort sent to another realm or thread. bronze's MessageChannel is
// one thread's: its two ports deliver to one another directly. To carry one
// away, the port is taken out of the program's hands here and kept as a
// bridge, a PortChannel goes between the threads, and the receiver is given a
// port of a MessageChannel of its own whose other end is a bridge as well. A
// message then goes port -> bridge -> channel -> bridge -> port, cloned by
// serializeMessage on the way, so ports and transferables inside it cross too.

#include "bronze_host/host_builder.h"

#include <cstdint>
#include <memory>
#include <utility>

namespace bro::bronze_host {

struct PortChannel;

// One end of a channel, on its way in a Message. Dropped without having been
// received, it closes the channel.
class PortEnd {
public:
    PortEnd() = default;
    PortEnd(std::shared_ptr<PortChannel> channel, int side) : channel_(std::move(channel)), side_(side) {}
    PortEnd(PortEnd&& o) noexcept : channel_(std::move(o.channel_)), side_(o.side_) {}
    PortEnd& operator=(PortEnd&& o) noexcept;
    PortEnd(const PortEnd&) = delete;
    PortEnd& operator=(const PortEnd&) = delete;
    ~PortEnd();

    explicit operator bool() const { return channel_ != nullptr; }

private:
    friend Value receivePort(PortEnd end);
    std::shared_ptr<PortChannel> channel_;
    int side_ = 0;
};

// Whether `v` is a MessagePort, and one that can still be transferred.
bool isMessagePort(Value v);
bool isDetachedPort(Value v);

// Takes `port` (the program's, left detached) for another realm.
PortEnd sendPort(Value port);
// The port the receiving realm's program is given.
Value receivePort(PortEnd end);

// The bridges of a compartment of this thread go, and their channels with
// them.
void closeRealmPorts(uint64_t compartment);

}  // namespace bro::bronze_host
