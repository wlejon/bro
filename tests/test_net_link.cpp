// A connection (src/net/link.h) over made-up networks: slow, far, lossy,
// jittery. Time is made up too, so ten seconds of traffic take a moment and
// every run is the same.

#include "net/link.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <vector>

using namespace bro::net;

namespace {

int failures = 0;

#define CHECK(cond, ...)                              \
    do {                                              \
        if (!(cond)) {                                \
            ++failures;                               \
            std::printf("FAIL %s:%d %s: ", __FILE__, __LINE__, #cond); \
            std::printf(__VA_ARGS__);                 \
            std::printf("\n");                        \
        }                                             \
    } while (0)

struct Random {
    uint64_t s = 1;
    uint64_t next() {
        s ^= s << 13, s ^= s >> 7, s ^= s << 17;
        return s;
    }
    uint64_t below(uint64_t n) { return next() % n; }
    double unit() { return static_cast<double>(next() % 1'000'000) / 1e6; }
};

struct Path {
    double mbit = 100;
    Micros delay = 10'000;  // one way
    Micros jitter = 0;
    double loss = 0;
    double twice = 0;
    size_t buffer = 256 * 1024;  // before the bottleneck drops
};

struct Bottleneck {
    Path path;
    Micros freeAt = 0;
};

using Datagrams = std::multimap<Micros, std::pair<Link*, std::vector<uint8_t>>>;

struct World {
    Micros now = 1'000'000;
    Random random;
    Datagrams flying;
    std::vector<std::vector<uint8_t>> kept;  // to replay
    bool keep = false;

    struct End {
        std::unique_ptr<Link> link;
        Link* peer = nullptr;
        Bottleneck* out = nullptr;
        size_t bytesOut = 0;
    };
    std::deque<End> ends;

    static SessionKeys keys() {
        const KeyPair a = KeyPair::make(), b = KeyPair::make();
        const uint8_t transcript[] = {1, 2, 3};
        SessionKeys k, l;
        CHECK(makeSessionKeys(a, b.open, transcript, k) && makeSessionKeys(b, a.open, transcript, l), "keys");
        CHECK(k.toServer.key == l.toServer.key && k.toClient.iv == l.toClient.iv && k.confirm == l.confirm, "both ends agree");
        return k;
    }

    std::pair<Link*, Link*> connect(Bottleneck& there, Bottleneck& back) {
        const SessionKeys k = keys();
        const Micros rtt = there.path.delay + back.path.delay;
        End& a = ends.emplace_back();
        a.link = std::make_unique<Link>(k, false, 1, rtt, now);
        a.out = &there;
        End& b = ends.emplace_back();
        b.link = std::make_unique<Link>(k, true, 2, rtt, now);
        b.out = &back;
        a.peer = b.link.get();
        b.peer = a.link.get();
        return {a.link.get(), b.link.get()};
    }

    void put(End& from, std::vector<uint8_t> datagram) {
        const Path& p = from.out->path;
        from.bytesOut += datagram.size();
        if (keep) kept.push_back(datagram);
        const double perByte = 8 / p.mbit;  // microseconds
        const Micros start = std::max(from.out->freeAt, now);
        if (static_cast<double>(start - now) / perByte > static_cast<double>(p.buffer)) return;
        from.out->freeAt = start + static_cast<Micros>(std::ceil(static_cast<double>(datagram.size()) * perByte));
        if (random.unit() < p.loss) return;
        for (int copies = random.unit() < p.twice ? 2 : 1; copies--;) {
            const Micros late = p.jitter ? static_cast<Micros>(random.below(static_cast<uint64_t>(p.jitter))) : 0;
            flying.emplace(from.out->freeAt + p.delay + late, std::make_pair(from.peer, datagram));
        }
    }

    /// Until `until`; `each` runs at every step, and ends it by returning true.
    void run(Micros until, const std::function<bool()>& each) {
        while (now < until) {
            while (!flying.empty() && flying.begin()->first <= now) {
                auto [to, bytes] = std::move(flying.begin()->second);
                flying.erase(flying.begin());
                to->arrived(bytes, now);
            }
            if (each()) return;
            Micros wake = std::min(until, now + 50'000);
            for (End& e : ends) {
                uint8_t out[kMaxDatagram];
                while (const size_t n = e.link->next(out, now)) put(e, {out, out + n});
                wake = std::min(wake, e.link->wake());
            }
            if (!flying.empty()) wake = std::min(wake, flying.begin()->first);
            now = std::max(now + 1, wake);
        }
    }
};

std::vector<uint8_t> message(uint32_t number, size_t size) {
    std::vector<uint8_t> m(4 + size);
    std::memcpy(m.data(), &number, 4);
    for (size_t i = 0; i < size; ++i) m[4 + i] = static_cast<uint8_t>(number * 31 + i * 7);
    return m;
}

uint32_t numberOf(const LinkMessage& m, const char* where) {
    uint32_t n = 0;
    CHECK(m.data.size() >= 4, "%s: a message of %zu bytes", where, m.data.size());
    std::memcpy(&n, m.data.data(), 4);
    CHECK(m.data == message(n, m.data.size() - 4), "%s: message %u is damaged", where, n);
    return n;
}

// How much of the path one connection uses, and how long what it sends queues.
void bulk(const char* name, const Path& path, double least, double mostQueueMs) {
    World w;
    Bottleneck there{path}, back{path};
    auto [a, b] = w.connect(there, back);
    const Micros start = w.now;
    const size_t size = 50'000;
    size_t got = 0, gotLate = 0;
    uint32_t sent = 0;
    std::vector<Micros> queues;
    Micros sampled = 0;
    const Micros length = std::max<Micros>(6'000'000, 60 * path.delay);
    w.run(start + length, [&] {
        while (static_cast<size_t>(sent) * size < got + static_cast<size_t>(path.mbit * 125'000)) a->send(message(sent++, size), {}, w.now);
        while (auto m = b->receive()) {
            got += m->data.size();
            if (w.now > start + length / 2) gotLate += m->data.size();
        }
        if (w.now > start + length / 2 && w.now > sampled + 1000) {
            queues.push_back(std::max<Micros>(there.freeAt - w.now, 0));
            sampled = w.now;
        }
        return false;
    });
    std::sort(queues.begin(), queues.end());
    const double used = static_cast<double>(gotLate) * 8 / static_cast<double>(length / 2) / path.mbit;
    const double queue = static_cast<double>(queues[queues.size() * 95 / 100]) / 1000;
    const LinkStats s = a->stats(w.now);
    std::printf("%-22s uses %3.0f%% of %.0f Mbit/s, queue %.1f ms (95%%), ping %.1f ms, loss %.1f%%\n", name, used * 100,
                path.mbit, queue, s.pingMs, s.packetLoss * 100);
    CHECK(used >= least, "%s", name);
    CHECK(queue <= mostQueueMs, "%s", name);
}

// Everything at once over a bad path: all channels, all sizes, both ways.
void everything(const char* name, const Path& path, uint64_t seed) {
    World w;
    w.random.s = seed;
    Bottleneck there{path}, back{path};
    auto [a, b] = w.connect(there, back);
    Link* ends[2] = {a, b};
    constexpr uint32_t kEach = 250;
    uint32_t sent[2][kNetLaneCount] = {}, got[2][kNetLaneCount] = {};
    uint32_t loose[2] = {};
    std::map<uint32_t, int> looseGot[2];
    Micros nextAt = 0;
    bool done = false;
    w.run(w.now + 200'000'000, [&] {
        done = true;
        for (int e = 0; e < 2; ++e) {
            while (auto m = ends[e]->receive()) {
                const uint32_t n = numberOf(*m, name);
                if (n >= 1'000'000) CHECK(++looseGot[e][n] == 1, "%s: unreliable %u came twice", name, n);
                else {
                    CHECK(n == got[e][m->channel], "%s: channel %d got %u, wanted %u", name, m->channel, n, got[e][m->channel]);
                    got[e][m->channel] = n + 1;
                }
            }
        }
        if (w.now >= nextAt) {
            nextAt = w.now + static_cast<Micros>(w.random.below(8000));
            for (int e = 0; e < 2; ++e) {
                for (int c = 0; c < kNetLaneCount; ++c) {
                    if (sent[e][c] == kEach || w.random.below(2)) continue;
                    const uint64_t kind = w.random.below(100);
                    const size_t size = kind == 0 ? 150'000 : kind < 10 ? 5000 : w.random.below(300);
                    ends[e]->send(message(sent[e][c]++, size), {true, c, w.random.below(2) == 0}, w.now);
                }
                const size_t size = w.random.below(20) == 0 ? 9000 : w.random.below(900);
                ends[e]->send(message(1'000'000 + loose[e]++, size), {false, 3, w.random.below(2) == 0}, w.now);
            }
        }
        for (int e = 0; e < 2; ++e)
            for (int c = 0; c < kNetLaneCount; ++c) done = done && got[e][c] == kEach;
        return done;
    });
    CHECK(done, "%s: not everything arrived", name);
    CHECK(a->state() == Link::State::Open && b->state() == Link::State::Open, "%s: still open", name);
    const double arrived = static_cast<double>(looseGot[1].size()) / std::max(loose[0], 1u);
    std::printf("%-22s all in order after %.1f s; %.0f%% of the unreliable arrived\n", name,
                static_cast<double>(w.now - 1'000'000) / 1e6, arrived * 100);
    CHECK(arrived > (1 - path.loss) * 0.75, "%s", name);
}

// A voice while a file goes the same way.
void voice(const char* name, const Path& path, double mostMs) {
    World w;
    Bottleneck there{path}, back{path};
    auto [a, b] = w.connect(there, back);
    std::map<uint32_t, Micros> sentAt;
    std::vector<double> took;
    uint32_t number = 1'000'000, file = 0;
    size_t fileGot = 0;
    Micros nextAt = 0;
    const Micros start = w.now;
    w.run(start + 8'000'000, [&] {
        while (static_cast<size_t>(file) * 20'000 < fileGot + 4'000'000) a->send(message(file++, 20'000), {true, 1}, w.now);
        if (w.now >= nextAt) {
            nextAt = w.now + 10'000;
            sentAt[number] = w.now;
            a->send(message(number++, 120), {false, 0, true}, w.now);
        }
        while (auto m = b->receive()) {
            const uint32_t n = numberOf(*m, name);
            if (n >= 1'000'000) {
                took.push_back(static_cast<double>(w.now - sentAt[n]) / 1000);
                if (std::getenv("BRO_NET_TRACE") && took.back() > mostMs) std::printf("  at %.2f s: %.1f ms\n", static_cast<double>(sentAt[n] - start) / 1e6, took.back());
            }
            else fileGot += m->data.size();
        }
        return false;
    });
    std::sort(took.begin(), took.end());
    const double p99 = took[took.size() * 99 / 100];
    const double arrived = static_cast<double>(took.size()) / static_cast<double>(number - 1'000'000);
    std::printf("%-22s voice beside a file: %.1f ms typical, %.1f ms at 99%%, %.0f%% arrived; the file got %.0f Mbit/s\n",
                name, took[took.size() / 2], p99, arrived * 100, static_cast<double>(fileGot) / 1e6);
    CHECK(p99 <= mostMs, "%s", name);
    CHECK(arrived > (1 - path.loss) * 0.97, "%s", name);
}

void sharing() {
    World w;
    Bottleneck there{{.mbit = 50, .delay = 15'000}}, back{{.mbit = 50, .delay = 15'000}};
    Link* from[2];
    Link* to[2];
    size_t got[2] = {};
    for (int i = 0; i < 2; ++i) std::tie(from[i], to[i]) = w.connect(there, back);
    const Micros start = w.now;
    uint32_t sent[2] = {};
    w.run(start + 30'000'000, [&] {
        for (int i = 0; i < 2; ++i) {
            if (i == 1 && w.now < start + 3'000'000) continue;  // the second comes later
            while (from[i]->send(message(sent[i], 50'000), {}, w.now) && ++sent[i] % 8) {}
            while (auto m = to[i]->receive())
                if (w.now > start + 15'000'000) got[i] += m->data.size();
        }
        return false;
    });
    const double share = static_cast<double>(std::min(got[0], got[1])) / static_cast<double>(got[0] + got[1]);
    std::printf("two at once            the smaller share is %.0f%%\n", share * 100);
    CHECK(share > 0.25, "one starves the other");
}

void slowApp() {
    World w;
    Bottleneck there{{.mbit = 1000, .delay = 500}}, back{{.mbit = 1000, .delay = 500}};
    auto [a, b] = w.connect(there, back);
    constexpr uint32_t kCount = 300;
    for (uint32_t i = 0; i < kCount; ++i) CHECK(a->send(message(i, 100'000), {}, w.now), "queued");
    w.run(w.now + 20'000'000, [] { return false; });  // nobody takes anything for longer than the timeout
    CHECK(a->state() == Link::State::Open, "a peer that is slow is not gone");
    CHECK(w.ends[0].bytesOut < 7'000'000, "sent %zu bytes to someone not reading", w.ends[0].bytesOut);
    uint32_t got = 0;
    w.run(w.now + 20'000'000, [&] {
        while (auto m = b->receive()) CHECK(numberOf(*m, "slow app") == got++, "in order");
        return got == kCount;
    });
    CHECK(got == kCount, "got %u after waking", got);
    // One bigger than what may be on the way at a time.
    a->send(message(7, 12'000'000), {}, w.now);
    bool whole = false;
    w.run(w.now + 20'000'000, [&] {
        while (auto m = b->receive()) whole = numberOf(*m, "big") == 7;
        return whole;
    });
    CHECK(whole, "a 12 MB message");
    CHECK(!a->send(std::vector<uint8_t>(kMaxReliable + 1), {}, w.now), "too big is refused");
}

void closing() {
    for (uint64_t seed = 1; seed <= 40; ++seed) {
        World w;
        w.random.s = seed;
        Bottleneck there{{.mbit = 20, .delay = 20'000, .jitter = 5000, .loss = 0.1}}, back{there.path};
        auto [a, b] = w.connect(there, back);
        w.run(w.now + 100'000, [] { return false; });
        for (uint32_t i = 0; i < 10; ++i) a->send(message(i, 500), {}, w.now);
        a->close(1234, w.now);
        CHECK(!a->send(message(1, 1), {}, w.now), "closed");
        uint32_t got = 0;
        w.run(w.now + 3'000'000, [&] {
            while (auto m = b->receive()) CHECK(numberOf(*m, "closing") == got++, "in order");
            return b->state() == Link::State::Closed;
        });
        CHECK(got == 10, "seed %d: %u of the 10 sent before close() arrived", static_cast<int>(seed), got);
        CHECK(b->lost() && b->reason() == 1234, "seed %d: reason %d", static_cast<int>(seed), b->reason());
        CHECK(!a->lost(), "who closes is not told so");
        w.run(w.now + 6'000'000, [] { return false; });
        CHECK(a->finished(w.now) && b->finished(w.now), "both forgotten");
    }
    World w;
    Bottleneck there{{}}, back{{}};
    auto [a, b] = w.connect(there, back);
    w.run(w.now + 500'000, [] { return false; });
    const size_t quiet = w.ends[0].bytesOut;
    w.run(w.now + 20'000'000, [] { return false; });
    CHECK(a->state() == Link::State::Open && b->state() == Link::State::Open, "an idle connection stays");
    CHECK(w.ends[0].bytesOut - quiet < 4000, "%zu bytes to stay connected for 20 s", w.ends[0].bytesOut - quiet);
    there.path.loss = back.path.loss = 1;
    a->send(message(0, 10), {}, w.now);
    const Micros cut = w.now;
    w.run(w.now + 30'000'000, [&] { return a->state() == Link::State::Closed; });
    CHECK(a->lost() && a->reason() == kReasonTimeout, "the cable was pulled: reason %d", a->reason());
    CHECK(w.now - cut < 11'000'000, "noticed after %lld ms", static_cast<long long>((w.now - cut) / 1000));
}

// A break in the middle: both go on where they were.
void blackout() {
    World w;
    Bottleneck there{{.mbit = 50}}, back{{.mbit = 50}};
    auto [a, b] = w.connect(there, back);
    uint32_t sent = 0, got = 0;
    const Micros start = w.now;
    Micros resumed = 0;
    w.run(start + 12'000'000, [&] {
        const Micros t = w.now - start;
        there.path.loss = back.path.loss = t > 1'000'000 && t < 4'000'000 ? 1 : 0;
        while (sent < got + 100) a->send(message(sent++, 10'000), {}, w.now);
        while (auto m = b->receive()) {
            CHECK(numberOf(*m, "blackout") == got++, "in order");
            if (t > 4'000'000 && !resumed) resumed = t - 4'000'000;
        }
        return false;
    });
    std::printf("3 s without a network  data again %.0f ms after it is back, %.0f Mbit/s of 50 over all\n",
                static_cast<double>(resumed) / 1000, got * 10'000.0 * 8 / 9e6);
    CHECK(resumed > 0 && resumed < 1'200'000, "resumed after %lld us", static_cast<long long>(resumed));
}

void forged() {
    World w;
    w.keep = true;
    Bottleneck there{{}}, back{{}};
    auto [a, b] = w.connect(there, back);
    for (uint32_t i = 0; i < 50; ++i) a->send(message(i, 700), {}, w.now);
    uint32_t got = 0;
    w.run(w.now + 1'000'000, [&] {
        while (b->receive()) ++got;
        return false;
    });
    CHECK(got == 50, "got %u", got);
    for (auto d : w.kept) CHECK(!b->arrived(d, w.now), "a replayed or reflected packet is refused");
    // A new packet with any byte changed is refused; as it was, it is taken.
    a->send(message(50, 100), {true, 0, true}, w.now);
    uint8_t out[kMaxDatagram];
    const size_t n = a->next(out, w.now);
    for (size_t i = 5; i < n; ++i) {
        std::vector<uint8_t> d(out, out + n);
        d[i] ^= 0x40;
        CHECK(!b->arrived(d, w.now), "byte %zu changed", i);
    }
    CHECK(b->arrived({out, n}, w.now) && b->receive(), "the real one");

    // A peer with the keys that sends rubbish: it is cut off, and nothing breaks.
    int cut = 0;
    for (uint64_t seed = 1; seed <= 20'000; ++seed) {
        static const SessionKeys k = World::keys();
        Random r{seed * 7919};
        Link victim(k, true, 1, 1000, 1);
        if (r.below(2)) {
            victim.send(message(1, 3000), {}, 1);
            while (victim.next(out, 2000)) {}
        }
        PacketCipher seal(k.toServer, true);
        for (uint32_t number = 0; number < 3; ++number) {
            const size_t body = 1 + r.below(60);
            out[0] = static_cast<uint8_t>(PacketType::Data);
            std::memset(out + 1, 0, 4);
            std::memcpy(out + 5, &number, 4);
            for (size_t i = 0; i < body; ++i) {
                const uint64_t kind = r.below(4);
                out[9 + i] = static_cast<uint8_t>(kind == 0 ? r.below(256) : r.below(8));
            }
            seal.seal(number, {out, 9}, {out + 9, body}, out + 9 + body);
            victim.arrived({out, 9 + body + 16}, 3000 + number);
            while (victim.next(out, 3000 + number)) {}
            while (victim.receive()) {}
        }
        cut += victim.state() == Link::State::Closed;
    }
    CHECK(cut > 5'000, "only %d of the rubbish peers were cut off", cut);
}

// A game's small messages both ways for a while, then a state of 13 KB: what the
// small ones needed is not what the path carries, however unevenly they came.
void stateAfterFrames(const char* name, const Path& path, double mostMs) {
    std::vector<double> took;
    for (uint64_t seed = 1; seed <= 40; ++seed) {
        World w;
        w.random.s = seed * 7919;
        Bottleneck there{path}, back{path};
        auto [a, b] = w.connect(there, back);
        const Micros start = w.now, stateAt = start + 5'000'000;
        Micros nextAt = start;
        uint32_t number = 1'000'000;
        bool sent = false;
        double ms = 60'000;
        w.run(start + 30'000'000, [&] {
            if (w.now >= nextAt) {
                nextAt += 16'667;
                for (Link* end : {a, b}) end->send(message(number++, 150), {false, 1, true}, w.now);
            }
            if (!sent && w.now >= stateAt) sent = a->send(message(1, 13'440), {true, 0, true}, w.now);
            while (a->receive()) {}
            while (auto m = b->receive())
                if (numberOf(*m, name) == 1) ms = static_cast<double>(w.now - stateAt) / 1000;
            return ms < 60'000;
        });
        took.push_back(ms);
    }
    std::sort(took.begin(), took.end());
    std::printf("%-22s a state among frames: %.0f ms, at most %.0f ms\n", name, took[took.size() / 2], took.back());
    CHECK(took.back() <= mostMs, "%s", name);
}

}  // namespace

int main() {
    stateAfterFrames("fast internet", {.mbit = 100, .delay = 15'000}, 100);
    stateAfterFrames("jitter", {.mbit = 100, .delay = 20'000, .jitter = 40'000}, 250);
    stateAfterFrames("10% loss, jitter", {.mbit = 50, .delay = 20'000, .jitter = 40'000, .loss = 0.1}, 600);
    bulk("home network", {.mbit = 940, .delay = 150}, 0.85, 3);
    bulk("fast internet", {.mbit = 100, .delay = 15'000}, 0.88, 15);
    bulk("slow internet", {.mbit = 5, .delay = 30'000}, 0.85, 40);
    bulk("far away", {.mbit = 200, .delay = 100'000, .buffer = 4 << 20}, 0.6, 60);
    bulk("5% loss", {.mbit = 50, .delay = 20'000, .loss = 0.05}, 0.75, 25);
    bulk("Wi-Fi, bad", {.mbit = 40, .delay = 3'000, .jitter = 8'000, .loss = 0.1}, 0.6, 30);
    voice("home network", {.mbit = 300, .delay = 300}, 5);
    voice("fast internet", {.mbit = 50, .delay = 15'000}, 40);
    voice("slow internet", {.mbit = 5, .delay = 30'000}, 90);
    for (uint64_t seed = 1; seed <= 3; ++seed) {
        everything("clean", {}, seed);
        everything("10% loss", {.mbit = 50, .loss = 0.1}, seed);
        everything("30% loss, jitter", {.mbit = 50, .delay = 30'000, .jitter = 40'000, .loss = 0.3, .twice = 0.05}, seed);
    }
    sharing();
    slowApp();
    closing();
    blackout();
    forged();
    std::printf(failures ? "bro_net_link_test: %d FAILED\n" : "bro_net_link_test: all checks passed\n", failures);
    return failures ? 1 : 0;
}
