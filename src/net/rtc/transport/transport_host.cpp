#include "net/rtc/transport/transport_host.h"

#include <algorithm>
#include <chrono>
#include <cstring>
#include <utility>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#include <iphlpapi.h>
#else
#include <ifaddrs.h>
#include <net/if.h>
#include <netinet/in.h>
#include <sys/socket.h>
#endif

namespace bro::net::rtc {

namespace {

constexpr int kMostAtOnce = 64;  // datagrams, before the other peers have their turn
constexpr Micros kLongestSleep = 60'000'000;
constexpr size_t kMostAddresses = 16;

void addAddress(std::vector<NetAddress>& all, const sockaddr* at, uint16_t port) {
    NetAddress a;
    a.port = port;
    if (at->sa_family == AF_INET) {
        sockaddr_in v4;
        std::memcpy(&v4, at, sizeof v4);
        a.ip[10] = a.ip[11] = 0xFF;
        std::memcpy(a.ip.data() + 12, &v4.sin_addr, 4);
        const bool linkLocal = a.ip[12] == 169 && a.ip[13] == 254;
        if (a.ip[12] == 127 || a.ip[12] == 0 || linkLocal) return;
    } else if (at->sa_family == AF_INET6) {
        sockaddr_in6 v6;
        std::memcpy(&v6, at, sizeof v6);
        std::memcpy(a.ip.data(), &v6.sin6_addr, 16);
        const bool linkLocal = a.ip[0] == 0xFE && (a.ip[1] & 0xC0) == 0x80;
        const bool zeros = std::all_of(a.ip.begin(), a.ip.begin() + 10, [](uint8_t b) { return b == 0; });
        if (linkLocal || zeros) return;  // zeros: loopback, or no address
    } else {
        return;
    }
    if (std::find(all.begin(), all.end(), a) == all.end()) all.push_back(a);
}

}  // namespace

std::vector<NetAddress> localAddresses(uint16_t port) {
    std::vector<NetAddress> all;
#ifdef _WIN32
    constexpr ULONG kFlags = GAA_FLAG_SKIP_ANYCAST | GAA_FLAG_SKIP_MULTICAST | GAA_FLAG_SKIP_DNS_SERVER;
    std::vector<uint64_t> memory(4096);
    for (int tries = 0; tries < 4; ++tries) {
        ULONG size = static_cast<ULONG>(memory.size() * sizeof(uint64_t));
        auto* const first = reinterpret_cast<IP_ADAPTER_ADDRESSES*>(memory.data());
        const ULONG result = GetAdaptersAddresses(AF_UNSPEC, kFlags, nullptr, first, &size);
        if (result == ERROR_BUFFER_OVERFLOW) {
            memory.resize(size / sizeof(uint64_t) + 1024);
            continue;
        }
        if (result != NO_ERROR) break;
        for (const IP_ADAPTER_ADDRESSES* i = first; i; i = i->Next) {
            if (i->OperStatus != IfOperStatusUp || i->IfType == IF_TYPE_SOFTWARE_LOOPBACK) continue;
            for (const IP_ADAPTER_UNICAST_ADDRESS* a = i->FirstUnicastAddress; a; a = a->Next)
                if (a->DadState == IpDadStatePreferred) addAddress(all, a->Address.lpSockaddr, port);
        }
        break;
    }
#else
    ifaddrs* first = nullptr;
    if (getifaddrs(&first) != 0) return all;
    for (const ifaddrs* i = first; i; i = i->ifa_next)
        if (i->ifa_addr && (i->ifa_flags & IFF_UP) && !(i->ifa_flags & IFF_LOOPBACK)) addAddress(all, i->ifa_addr, port);
    freeifaddrs(first);
#endif
    // IPv4 in front: on a home network it is what surely works.
    std::stable_partition(all.begin(), all.end(), isIpv4);
    if (all.size() > kMostAddresses) all.resize(kMostAddresses);
    return all;
}

Micros TransportHost::now() {
    using namespace std::chrono;
    return duration_cast<microseconds>(steady_clock::now().time_since_epoch()).count() + 1;
}

TransportHost::TransportHost() : buffer_(65536), thread_(&TransportHost::run, this) {}

TransportHost::~TransportHost() {
    {
        const std::lock_guard<std::mutex> lock(mutex_);
        running_ = false;
    }
    waiter_.wake();
    thread_.join();
}

void TransportHost::post(std::function<void(Micros)> work) {
    {
        const std::lock_guard<std::mutex> lock(mutex_);
        work_.push_back(std::move(work));
    }
    waiter_.wake();
}

TransportHost::Peer* TransportHost::add(TransportConfig config, PeerTransport::Callbacks callbacks, uint16_t port) {
    auto socket = UdpSocket::open(port, waiter_);
    if (!socket) return nullptr;
    const bool follows = config.ice.hosts.empty();
    if (follows) config.ice.hosts = localAddresses(socket->port());
    const std::vector<NetAddress> hosts = config.ice.hosts;
    if (config.ice.hosts.empty()) {
        // On no network: whoever else is on this machine can still be reached.
        NetAddress self;
        self.port = socket->port();
        self.ip[10] = self.ip[11] = 0xFF;
        self.ip[12] = 127;
        self.ip[15] = 1;
        config.ice.hosts = {self};
        config.ice.allowLoopback = true;
    }
    auto peer = std::make_unique<Peer>();
    peer->socket = std::move(socket);
    peer->hosts = hosts;
    peer->follows = follows;
    for (IceServer& s : config.ice.servers) {
        if (s.way == ServerWay::Udp) continue;
        const size_t index = peer->streams.size();
        peer->streams.push_back({s, nullptr});  // opened when something is sent
        s.address = standInFor(index);
    }
    callbacks.send = [this, to = peer.get()](const NetAddress& address, ByteView d) { send(*to, address, d); };
    peer->transport = std::make_unique<PeerTransport>(std::move(config), std::move(callbacks));
    peers_.push_back(std::move(peer));
    return peers_.back().get();
}

void TransportHost::open(Peer& peer, size_t i) {
    const IceServer& s = peer.streams[i].server;
    peer.streams[i].stream = std::make_unique<ServerStream>(s.address, s.way, s.host, i, waiter_, now());
}

void TransportHost::send(Peer& peer, const NetAddress& to, ByteView datagram) {
    for (size_t i = 0; i < peer.streams.size(); ++i) {
        if (to != standInFor(i)) continue;
        const auto& stream = peer.streams[i].stream;
        if (!stream || stream->over()) {
            if (peer.gone) return;
            open(peer, i);
        }
        stream->send(datagram);
        return;
    }
    peer.socket->send(to, datagram);
}

void TransportHost::remove(Peer* peer) {
    if (!peer || peer->gone) return;
    peer->gone = true;
    peer->transport->close(now());
}

void TransportHost::receive(Peer& peer) {
    for (size_t i = 0; i < peer.streams.size() && !peer.gone; ++i) {
        ServerStream* const stream = peer.streams[i].stream.get();
        if (!stream) continue;
        const bool alive = stream->poll(now(), [&](ByteView message) {
            if (!peer.gone) peer.transport->receive(standInFor(i), message, now());
        });
        if (!alive && !peer.gone) peer.transport->ice().serverLost(standInFor(i), now());
    }
    NetAddress from;
    for (int i = 0; i < kMostAtOnce && !peer.gone; ++i) {
        const auto size = peer.socket->receive(from, buffer_);
        if (!size) return;
        peer.transport->receive(from, ByteView(buffer_).first(*size), now());
    }
    // There may be more, for which the socket will not wake the waiter again.
    waiter_.wake();
}

void TransportHost::lookAtAddresses() {
    const std::vector<NetAddress> found = localAddresses(0);
    for (size_t i = 0; i < peers_.size(); ++i) {
        Peer& p = *peers_[i];
        if (p.gone || !p.follows) continue;
        std::vector<NetAddress> hosts = found;
        for (NetAddress& h : hosts) h.port = p.socket->port();
        if (std::is_permutation(hosts.begin(), hosts.end(), p.hosts.begin(), p.hosts.end())) continue;
        const bool fewer = std::any_of(p.hosts.begin(), p.hosts.end(), [&](const NetAddress& h) {
            return std::find(hosts.begin(), hosts.end(), h) == hosts.end();
        });
        p.hosts = hosts;
        // A connection from an address that is gone would only fall silent.
        // The next message to the server opens another.
        if (fewer)
            for (Peer::Stream& s : p.streams) s.stream.reset();
        p.transport->ice().setHosts(std::move(hosts), now());
    }
}

void TransportHost::run() {
    for (;;) {
        std::vector<std::function<void(Micros)>> work;
        bool running;
        {
            const std::lock_guard<std::mutex> lock(mutex_);
            work.swap(work_);
            running = running_;
        }
        for (const auto& w : work) w(now());
        if (!running) break;
        if (!peers_.empty() && watch_.due(now())) lookAtAddresses();

        // Callbacks may add peers, so by index; they are freed only below.
        for (size_t i = 0; i < peers_.size(); ++i) {
            Peer& p = *peers_[i];
            if (!p.gone) receive(p);
            if (!p.gone) p.transport->tick(now());
            if (!p.gone && p.session) p.session->tick(now());
        }
        std::erase_if(peers_, [](const std::unique_ptr<Peer>& p) { return p->gone; });

        Micros at = watch_.wake();
        for (const auto& p : peers_) {
            at = std::min(at, p->transport->wake());
            if (p->session) at = std::min(at, p->session->wake());
            for (const auto& s : p->streams)
                if (s.stream) at = std::min(at, s.stream->wake());
        }
        waiter_.wait(peers_.empty() ? -1 : std::clamp<Micros>(at - now(), 0, kLongestSleep));
    }
    for (size_t i = 0; i < peers_.size(); ++i) remove(peers_[i].get());
    peers_.clear();
}

}  // namespace bro::net::rtc
