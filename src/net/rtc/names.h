#pragma once
// Addresses for names: those of STUN and TURN servers, asked of the system, and
// the "<uuid>.local" ones that stand for a host in a candidate, asked of the
// local network by multicast DNS (RFC 6762). It also answers there for the
// names it gave this machine's own addresses.
//
// Everything may be called from any thread. The answers come on threads of its
// own; an empty one says there is no such name.

#include "net/udp_socket.h"

#include <condition_variable>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace bro::net::rtc {

class Names {
public:
    using Found = std::function<void(std::vector<NetAddress>)>;

    Names();
    ~Names();  // stop()
    Names(const Names&) = delete;
    Names& operator=(const Names&) = delete;

    /// A server's name, or an address as text. The addresses have `port`.
    void lookup(const std::string& host, uint16_t port, Found found);
    /// A name ending in ".local". The addresses have no port.
    void resolveLocal(const std::string& name, Found found);
    /// The name of one of this machine's addresses, the same every time.
    std::string nameOf(const NetAddress& address);
    /// Nothing is answered any more once it returns.
    void stop();

private:
    struct Asked {
        std::vector<Found> found;
        int64_t since = 0;  // ms
        int64_t askAt = 0;
        int times = 0;
    };
    struct Lookups {  // outlives this for a lookup that takes its time
        std::mutex mutex;
        bool stopped = false;
    };
    class Multicast;  // the sockets

    void run();
    void ensureThread();
    void take(const std::vector<uint8_t>& message, Multicast& sockets, size_t from);

    std::shared_ptr<Lookups> lookups_;
    std::mutex mutex_;  // guards the rest
    std::condition_variable changed_;
    std::map<std::string, Asked> asked_;
    std::map<std::string, NetAddress> ours_;
    bool stopped_ = false;
    std::thread thread_;
};

}  // namespace bro::net::rtc
