// The net service (src/net/net_service.h) over this machine's own network:
// real sockets, a real clock, two services as two processes would have.

#include "net/handshake.h"
#include "net/net_service.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <functional>
#include <thread>
#include <vector>

#ifndef _WIN32
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

using namespace bro::net;
using Clock = std::chrono::steady_clock;

namespace {

int failures = 0;

#define CHECK(cond, ...)                                               \
    do {                                                               \
        if (!(cond)) {                                                 \
            ++failures;                                                \
            std::printf("FAIL %s:%d %s: ", __FILE__, __LINE__, #cond); \
            std::printf(__VA_ARGS__);                                  \
            std::printf("\n");                                         \
        }                                                              \
    } while (0)

double msSince(Clock::time_point t) { return std::chrono::duration<double, std::milli>(Clock::now() - t).count(); }

struct Peer {
    explicit Peer(NetService& s) : service(s), sub(s.createSubscriber()) {
        sub->onHostResult = [this](bool ok) { hosting = ok ? 1 : -1; };
        sub->onConnect = [this](uint32_t c) { conns.push_back(c); };
        sub->onDisconnect = [this](uint32_t c, int r) {
            std::erase(conns, c);
            reason = r;
            ++gone;
        };
        sub->onMessage = [this](NetworkMessage&& m) {
            if (onMessage) onMessage(m);
        };
    }
    ~Peer() { service.destroySubscriber(sub); }
    NetService& service;
    NetSubscriber* sub;
    int hosting = 0, reason = -1, gone = 0;
    std::vector<uint32_t> conns;
    std::function<void(NetworkMessage&)> onMessage;
};

bool until(std::initializer_list<Peer*> peers, double ms, const std::function<bool()>& done) {
    const auto start = Clock::now();
    for (;;) {
        for (Peer* p : peers) p->sub->poll();
        if (done()) return true;
        if (msSince(start) > ms) return false;
        std::this_thread::yield();
    }
}

constexpr uint16_t kPort = 47811;
const std::string kHere = "127.0.0.1:" + std::to_string(kPort);

void traffic() {
    NetService a, b;
    Peer host(a), guest(b);
    host.sub->host(kPort);
    CHECK(until({&host}, 2000, [&] { return host.hosting == 1; }), "hosting");
    {
        Peer second(b);
        second.sub->host(kPort);
        CHECK(until({&second}, 2000, [&] { return second.hosting == -1; }), "a taken port is refused");
    }
    const auto start = Clock::now();
    guest.sub->connect(kHere);
    CHECK(until({&host, &guest}, 2000, [&] { return host.conns.size() == 1 && guest.conns.size() == 1; }), "connected");
    std::printf("connected in %.1f ms\n", msSince(start));
    ConnectionStats s;
    CHECK(host.sub->getConnectionStats(host.conns[0], s) && s.address.starts_with("127.0.0.1:"), "address %s", s.address.c_str());
    CHECK(guest.sub->getConnectionStats(guest.conns[0], s) && s.address == kHere, "address %s", s.address.c_str());

    // There and back.
    host.onMessage = [&](NetworkMessage& m) { host.sub->send(m.connection, std::move(m.data), {false, m.channel, true}); };
    std::vector<double> took;
    bool back = false;
    guest.onMessage = [&](NetworkMessage&) { back = true; };
    for (int i = 0; i < 2000; ++i) {
        back = false;
        const auto sent = Clock::now();
        guest.sub->send(guest.conns[0], std::vector<uint8_t>(100), {false, 2, true});
        if (until({&host, &guest}, 100, [&] { return back; })) took.push_back(msSince(sent));
    }
    std::sort(took.begin(), took.end());
    CHECK(took.size() > 1950, "%zu of 2000 came back", took.size());
    std::printf("there and back: %.3f ms typical, %.3f ms at 99%%\n", took[took.size() / 2], took[took.size() * 99 / 100]);
    CHECK(took[took.size() / 2] < 1, "too slow for one machine");

    // As much as it takes, in order, to an app that is slow at first.
    size_t got = 0;
    uint32_t next = 0;
    host.onMessage = [&](NetworkMessage& m) {
        uint32_t n = 0;
        std::memcpy(&n, m.data.data(), 4);
        CHECK(n == next++ && m.channel == 5, "message %u on %d, wanted %u", n, m.channel, next - 1);
        got += m.data.size();
    };
    constexpr uint32_t kCount = 6000;
    constexpr size_t kSize = 40'000;
    const auto begun = Clock::now();
    for (uint32_t i = 0; i < kCount; ++i) {
        std::vector<uint8_t> data(kSize);
        std::memcpy(data.data(), &i, 4);
        guest.sub->send(guest.conns[0], std::move(data), {true, 5});
        if (i == 1000) std::this_thread::sleep_for(std::chrono::milliseconds(300));
        until({&host, &guest}, 20'000, [&] { return i * kSize < got + (40u << 20); });
    }
    CHECK(until({&host, &guest}, 20'000, [&] { return got == kCount * kSize; }), "%zu of %zu bytes", got, kCount * kSize);
    std::printf("%.0f Mbit/s\n", static_cast<double>(got) * 8 / 1e3 / msSince(begun));

    // Through a bad network, every reliable one still arrives.
    got = 0;
    next = 0;
    guest.sub->simulate(guest.conns[0], {0.2f, 5'000, 30'000});
    for (uint32_t i = 0; i < 300; ++i) {
        std::vector<uint8_t> data(500);
        std::memcpy(data.data(), &i, 4);
        guest.sub->send(guest.conns[0], std::move(data), {true, 5});
    }
    CHECK(until({&host, &guest}, 20'000, [&] { return next == 300; }), "%u of 300 through loss", next);
    guest.sub->simulate(guest.conns[0], {});

    // A kick gives its reason; what was said before it arrives first.
    int heard = 0;
    guest.onMessage = [&](NetworkMessage&) { heard += guest.gone == 0; };
    host.sub->send(host.conns[0], {1, 2, 3}, {});
    host.sub->disconnect(host.conns[0], -77);
    CHECK(until({&host, &guest}, 3000, [&] { return guest.gone == 1; }), "kicked");
    CHECK(guest.reason == -77 && heard == 1, "reason %d, heard %d", guest.reason, heard);

    // Off and on again at the same port at once.
    host.conns.clear();
    host.sub->closeHost();
    host.hosting = 0;
    host.sub->host(kPort);
    CHECK(until({&host}, 2000, [&] { return host.hosting == 1; }), "hosting again");
    guest.sub->connect("[::1]:" + std::to_string(kPort));
    CHECK(until({&host, &guest}, 2000, [&] { return host.conns.size() == 1 && guest.conns.size() == 1; }), "over IPv6");
}

void ending() {
    NetService b;
    Peer guest(b);
    {
        NetService a;
        Peer host(a);
        host.sub->host(kPort);
        guest.sub->connect(kHere);
        CHECK(until({&host, &guest}, 3000, [&] { return !guest.conns.empty() && !host.conns.empty(); }), "connected");
    }
    CHECK(until({&guest}, 1000, [&] { return guest.gone == 1; }), "a host that ends says so");
    guest.sub->connect("nonsense");
    bool refused = false;
    guest.sub->onConnectResult = [&](bool ok) { refused = !ok; };
    CHECK(until({&guest}, 1000, [&] { return refused; }), "an address that is none");
    const auto start = Clock::now();
    guest.sub->connect("127.0.0.1:9");
    CHECK(until({&guest}, 12'000, [&] { return guest.gone == 2; }), "nobody there");
    CHECK(guest.reason == kReasonTimeout && msSince(start) > 9000, "reason %d after %.0f ms", guest.reason, msSince(start));
}

#ifndef _WIN32
// Another program has the port, over IPv4 alone.
void portTaken() {
    const int other = socket(AF_INET, SOCK_DGRAM, 0);
    sockaddr_in at{};
    at.sin_family = AF_INET;
    at.sin_port = htons(kPort);
    CHECK(bind(other, reinterpret_cast<sockaddr*>(&at), sizeof at) == 0, "the other program's");
    NetService a;
    Peer host(a);
    host.sub->host(kPort);
    CHECK(until({&host}, 2000, [&] { return host.hosting != 0; }) && host.hosting == -1, "a port another program has");
    close(other);
}
#endif

void handshake() {
    const NetAddress here = *NetAddress::parse("10.0.0.1:5"), there = *NetAddress::parse("[fe80::1%3]:6");
    CHECK(there.toString() == "[fe80::1%3]:6" && here.toString() == "10.0.0.1:5", "%s", there.toString().c_str());
    for (const char* bad : {"", ":", "1.2.3.4", "1.2.3:4", "1.2.3.4:0", "1.2.3.4:65536", "1.2.3.4:5x", "[::1:5", "host:5"})
        CHECK(!NetAddress::parse(bad), "%s", bad);
    Greeter greeter;
    Dialer dialer(7);
    uint8_t out[kMaxDatagram], answer[kMaxDatagram];
    size_t reply = 0;
    const size_t n = dialer.hello(out);
    CHECK(!greeter.read({out, n}, here, 1000, answer, reply) && reply > 0 && reply < n, "a cookie first");
    CHECK(dialer.read({answer, reply}) == Dialer::Answer::SayAgain, "say again");
    dialer.hello(out);
    CHECK(!greeter.read({out, n}, there, 2000, answer, reply), "from another address");
    CHECK(!greeter.read({out, n}, here, 20'000'000, answer, reply), "too late");
    const auto hello = greeter.read({out, n}, here, 2000, answer, reply);
    CHECK(hello && hello->rtt == 1000 && hello->clientId == 7, "taken");
    SessionKeys keys;
    reply = Greeter::accept(*hello, 9, keys, answer);
    for (size_t i = 5; i < reply; ++i) {
        answer[i] ^= 1;
        CHECK(dialer.read({answer, reply}) == Dialer::Answer::None, "an Accept with byte %zu changed", i);
        answer[i] ^= 1;
    }
    CHECK(dialer.read({answer, reply}) == Dialer::Answer::Accepted && dialer.serverId == 9, "accepted");
    CHECK(dialer.keys.toServer.key == keys.toServer.key, "the same keys");
}

}  // namespace

int main() {
    handshake();
#ifndef _WIN32
    portTaken();
#endif
    traffic();
    ending();
    std::printf(failures ? "bro_net_service_test: %d FAILED\n" : "bro_net_service_test: all checks passed\n", failures);
    return failures ? 1 : 0;
}
