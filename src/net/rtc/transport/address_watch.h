#pragma once
// Says when to look whether this machine has other addresses than before: it
// went from Wi-Fi to a cable, or woke up elsewhere.

#include "net/link.h"
#include "net/udp_socket.h"

#include <atomic>

namespace bro::net::rtc {

class AddressWatch {
public:
    /// `waiter` is woken when the system tells of a change.
    explicit AddressWatch(NetWaiter& waiter);
    ~AddressWatch();
    AddressWatch(const AddressWatch&) = delete;
    AddressWatch& operator=(const AddressWatch&) = delete;

    /// Whether it is time to look now. On one thread, as is wake().
    bool due(Micros now);
    /// When due() is worth another call, if the waiter is not woken before.
    Micros wake() const { return at_; }

    /// For the system's notice, from any thread.
    void changed();

private:
    NetWaiter& waiter_;
    std::atomic<bool> changed_{false};
    void* notice_ = nullptr;  // null where the system is asked every now and then
    Micros at_ = 0;
};

}  // namespace bro::net::rtc
