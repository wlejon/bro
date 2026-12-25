// The session half of WebRTC, two ends in one process with time passed in:
//
//   channels    everything reliable arrives once and in order over a link that
//               drops, repeats, delays and damages packets; unreliable messages
//               arrive whole or not at all; channels close at both ends
//   bulk        a transfer fills a fast path, though some of it is lost
//   shutdown    an association ends in good order with all it had to send sent
//   hostile     damaged packets with a right checksum, and rubbish, harm nothing
//   sdp         descriptions survive being written and read; bad ones are refused
//   jsep        offers, answers, bundling, renegotiation, rollback and glare
//   simulcast   which encodings both ends agree on, whoever asked for them
//   codecs      those only received are not sent; H.264's level is agreed
//
//   bro_rtc_session_test [part [seed]]    a part by its name, or all of them

#include "net/rtc/session/data_transport.h"
#include "net/rtc/session/jsep.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <map>
#include <memory>
#include <random>
#include <string>
#include <utility>
#include <vector>

using namespace bro::net::rtc;

namespace {

std::string gWhere;

[[noreturn]] void broken(const char* what, int line) {
    std::printf("BROKEN  %s\n        line %d, in %s\n", what, line, gWhere.c_str());
    std::fflush(stdout);
    std::_Exit(1);
}
#define CHECK(cond) do { if (!(cond)) broken(#cond, __LINE__); } while (0)

// ---- the link -------------------------------------------------------------

struct LinkQuality {
    double loss = 0;
    double repeat = 0;
    double damage = 0;
    double delay = 20;
    double jitter = 0;
    double kbps = 0;      // 0: as much as one likes
    double queue = 100;   // ms, before the narrow place; what finds it full is lost
};

struct Received {
    std::vector<Buffer> messages;
    std::vector<bool> text;
    ChannelInit init;
    bool open = false;
    bool closed = false;
    int low = 0;
};

struct End {
    std::unique_ptr<DataTransport> transport;
    std::map<ChannelHandle, Received> channels;
    bool connected = false;
    bool disconnected = false;
    std::string error;

    ChannelHandle named(const std::string& label) const {
        for (const auto& [handle, channel] : channels) {
            if (channel.init.label == label) return handle;
        }
        return 0;
    }
    ChannelHandle create(const ChannelInit& init, double now) {
        CreateError error = CreateError::None;
        const ChannelHandle handle = transport->create(init, now, error);
        CHECK(handle != 0 && error == CreateError::None);
        channels[handle].init = init;
        return handle;
    }
};

struct World {
    struct Flying {
        double due;
        int to;
        Buffer bytes;
    };
    End ends[2];
    std::vector<Flying> flying;
    std::mt19937 rng;
    LinkQuality link;
    double now = 1000;
    size_t packets = 0;
    double freeAt[2] = {0, 0};

    World(uint32_t seed, LinkQuality quality, SctpConfig a = {}, SctpConfig b = {}) : rng(seed), link(quality) {
        SctpConfig configs[2] = {std::move(a), std::move(b)};
        for (int i = 0; i < 2; ++i) {
            configs[i].random = [this] { return static_cast<uint32_t>(rng()); };
            End& end = ends[i];
            DataTransportCallbacks on;
            on.sendPacket = [this, i](ByteSpan packet) { put(1 - i, packet); };
            on.onConnected = [&end] { end.connected = true; };
            on.onDisconnected = [&end](const std::string& error) {
                end.disconnected = true;
                end.error = error;
            };
            on.onChannel = [&end](ChannelHandle handle, const ChannelInit& init) {
                end.channels[handle].init = init;
                end.channels[handle].open = true;
            };
            on.onOpen = [&end](ChannelHandle handle) { end.channels[handle].open = true; };
            on.onMessage = [&end](ChannelHandle handle, bool text, Buffer data) {
                end.channels[handle].messages.push_back(std::move(data));
                end.channels[handle].text.push_back(text);
            };
            on.onBufferedAmountLow = [&end](ChannelHandle handle) { ++end.channels[handle].low; };
            on.onClosed = [&end](ChannelHandle handle, const std::string&) { end.channels[handle].closed = true; };
            end.transport = std::make_unique<DataTransport>(std::move(on), std::move(configs[i]));
        }
    }

    bool chance(double p) { return std::uniform_real_distribution<double>(0, 1)(rng) < p; }

    void put(int to, ByteSpan packet) {
        ++packets;
        CHECK(packet.size() <= 1180);
        double out = now;
        if (link.kbps > 0) {
            const double from = std::max(freeAt[to], now);
            if (from - now > link.queue) return;
            freeAt[to] = out = from + static_cast<double>(packet.size()) * 8 / link.kbps;
        }
        const int copies = chance(link.loss) ? 0 : chance(link.repeat) ? 2 : 1;
        for (int i = 0; i < copies; ++i) {
            Buffer bytes(packet.begin(), packet.end());
            if (chance(link.damage)) bytes[rng() % bytes.size()] ^= static_cast<uint8_t>(1u << (rng() % 8));
            const double late = std::uniform_real_distribution<double>(0, 1)(rng) * link.jitter;
            flying.push_back({out + link.delay + late, to, std::move(bytes)});
        }
    }

    /// Goes from one thing that happens to the next until `done`, or `ms` have passed.
    bool run(double ms, const std::function<bool()>& done) {
        const double end = now + ms;
        while (!done()) {
            double next = std::min(ends[0].transport->nextTimeout(), ends[1].transport->nextTimeout());
            for (const Flying& f : flying) next = std::min(next, f.due);
            if (next > end) {
                now = end;
                return done();
            }
            now = std::max(now, next);
            std::vector<Flying> arriving;
            for (size_t i = 0; i < flying.size();) {
                if (flying[i].due <= now) {
                    arriving.push_back(std::move(flying[i]));
                    flying.erase(flying.begin() + static_cast<std::ptrdiff_t>(i));
                } else {
                    ++i;
                }
            }
            for (const Flying& f : arriving) ends[f.to].transport->receive(f.bytes, now);
            for (End& e : ends) {
                if (e.transport->nextTimeout() <= now) e.transport->tick(now);
            }
        }
        return true;
    }

    void connect() {
        ends[0].transport->start(true, 256 * 1024, now);
        ends[1].transport->start(false, 256 * 1024, now);
        CHECK(run(60000, [&] { return ends[0].connected && ends[1].connected; }));
    }
};

Buffer payload(uint32_t number, size_t size) {
    Buffer b(std::max<size_t>(size, 4));
    for (size_t i = 0; i < b.size(); ++i) b[i] = static_cast<uint8_t>(number * 31 + i * 7);
    std::memcpy(b.data(), &number, 4);
    return b;
}

uint32_t numberOf(const Buffer& b) {
    CHECK(b.size() >= 4);
    uint32_t number = 0;
    std::memcpy(&number, b.data(), 4);
    CHECK(b == payload(number, b.size()));
    return number;
}

// ---- the parts ------------------------------------------------------------

void channels(uint32_t seed) {
    LinkQuality quality;
    const bool bad = seed % 4 != 0;
    quality.loss = bad ? 0.1 : 0;
    quality.repeat = bad ? 0.05 : 0;
    quality.damage = bad ? 0.03 : 0;
    quality.jitter = bad ? 30 : 0;
    SctpConfig a;
    a.interleaving = seed % 2 == 0;
    World w(seed, quality, a);

    ChannelInit reliable;
    reliable.label = "reliable";
    reliable.protocol = "chess";
    const ChannelHandle early = w.ends[0].create(reliable, w.now);  // before there is a connection
    w.connect();
    CHECK(w.run(30000, [&] { return w.ends[0].channels[early].open && w.ends[1].named("reliable") != 0; }));
    const ChannelHandle there = w.ends[1].named("reliable");
    CHECK(w.ends[1].channels[there].init.protocol == "chess" && w.ends[1].channels[there].init.ordered);
    CHECK(*w.ends[1].transport->channelInit(there)->id % 2 == 0);
    CHECK(w.ends[0].transport->association().interleaved() == (seed % 2 == 0));

    ChannelInit loose;
    loose.label = "loose";
    loose.ordered = false;
    const ChannelHandle unordered = w.ends[1].create(loose, w.now);
    ChannelInit once;
    once.label = "once";
    once.ordered = false;
    once.maxRetransmits = 0;
    const ChannelHandle fleeting = w.ends[0].create(once, w.now);
    ChannelInit brief;
    brief.label = "brief";
    brief.maxPacketLifeTime = 50;
    const ChannelHandle timed = w.ends[0].create(brief, w.now);
    ChannelInit agreed;
    agreed.label = "agreed";
    agreed.negotiated = true;
    agreed.id = 100;
    const ChannelHandle both[2] = {w.ends[0].create(agreed, w.now), w.ends[1].create(agreed, w.now)};

    constexpr uint32_t kCount = 120;
    w.ends[0].transport->setBufferedAmountLowThreshold(early, 1000);
    const auto sizeOf = [&](uint32_t i) { return i % 40 == 7 ? size_t{60000} : size_t{4} + (i * 97) % 3000; };
    for (uint32_t i = 0; i < kCount; ++i) {
        const Buffer data = payload(i, sizeOf(i));
        CHECK(w.ends[0].transport->sendBinary(early, data, w.now) == SendError::None);
        CHECK(w.ends[1].transport->sendBinary(unordered, data, w.now) == SendError::None);
        CHECK(w.ends[0].transport->sendBinary(fleeting, data, w.now) == SendError::None);
        CHECK(w.ends[0].transport->sendBinary(timed, data, w.now) == SendError::None);
        w.run(5, [] { return false; });
    }
    CHECK(w.ends[0].transport->sendText(both[0], "", w.now) == SendError::None);
    CHECK(w.ends[0].transport->sendText(both[0], "hello", w.now) == SendError::None);
    CHECK(w.ends[0].transport->sendBinary(early, Buffer(256 * 1024 + 1), w.now) == SendError::TooLarge);

    CHECK(w.run(300000, [&] {
        const ChannelHandle other = w.ends[0].named("loose");
        return w.ends[1].channels[there].messages.size() >= kCount && other != 0 &&
               w.ends[0].channels[other].messages.size() >= kCount && w.ends[1].channels[both[1]].messages.size() >= 2 &&
               w.ends[0].transport->association().inFlight() == 0 && w.ends[1].transport->association().inFlight() == 0;
    }));
    w.run(5000, [] { return false; });

    const auto& ordered = w.ends[1].channels[there].messages;
    CHECK(ordered.size() == kCount);
    for (uint32_t i = 0; i < kCount; ++i) CHECK(numberOf(ordered[i]) == i && ordered[i].size() == sizeOf(i));
    CHECK(w.ends[0].channels[early].low > 0 && w.ends[0].transport->bufferedAmount(early) == 0);

    std::vector<bool> seen(kCount);
    const auto& any = w.ends[0].channels[w.ends[0].named("loose")].messages;
    CHECK(any.size() == kCount);
    for (const Buffer& b : any) {
        CHECK(!seen[numberOf(b)]);
        seen[numberOf(b)] = true;
    }

    std::vector<bool> got(kCount);
    for (const Buffer& b : w.ends[1].channels[w.ends[1].named("once")].messages) {
        CHECK(!got[numberOf(b)] && b.size() == sizeOf(numberOf(b)));
        got[numberOf(b)] = true;
    }
    int64_t last = -1;
    for (const Buffer& b : w.ends[1].channels[w.ends[1].named("brief")].messages) {
        CHECK(static_cast<int64_t>(numberOf(b)) > last);
        last = numberOf(b);
    }
    if (!bad) CHECK(std::count(got.begin(), got.end(), true) == kCount);

    const Received& words = w.ends[1].channels[both[1]];
    CHECK(words.messages[0].empty() && words.text[0] && words.text[1]);
    CHECK(std::string(words.messages[1].begin(), words.messages[1].end()) == "hello");

    // What was sent before closing still arrives; the stream can be used again.
    const uint16_t id = *w.ends[0].transport->channelInit(early)->id;
    CHECK(w.ends[0].transport->sendBinary(early, payload(kCount, 5000), w.now) == SendError::None);
    w.ends[0].transport->close(early, w.now);
    CHECK(w.ends[0].transport->sendBinary(early, payload(0, 4), w.now) == SendError::NotOpen);
    CHECK(w.run(120000, [&] { return w.ends[0].channels[early].closed && w.ends[1].channels[there].closed; }));
    CHECK(w.ends[1].channels[there].messages.size() == kCount + 1);
    reliable.label = "again";
    const ChannelHandle again = w.ends[0].create(reliable, w.now);
    CHECK(*w.ends[0].transport->channelInit(again)->id == id);
    CHECK(w.ends[0].transport->sendText(again, "back", w.now) == SendError::None);
    CHECK(w.run(60000, [&] {
        const ChannelHandle h = w.ends[1].named("again");
        return h != 0 && w.ends[1].channels[h].messages.size() == 1;
    }));

    w.link = {};
    w.ends[0].transport->abort(w.now);
    CHECK(w.run(1000, [&] { return w.ends[1].disconnected; }) && w.ends[0].disconnected);
    CHECK(w.ends[1].channels[w.ends[1].named("again")].closed);
}

/// A transfer that never runs dry, over 50 Mbit/s, 40 ms there and back.
void bulk(uint32_t seed) {
    LinkQuality quality;
    quality.kbps = 50'000;
    quality.loss = seed == 0 ? 0 : 0.01;
    World w(seed, quality);
    ChannelInit init;
    init.label = "bulk";
    const ChannelHandle channel = w.ends[0].create(init, w.now);
    w.connect();
    size_t arrived = 0;
    uint32_t next = 0;
    double longest = 0;   // the round trip
    const auto go = [&](double ms) {
        const double end = w.now + ms;
        while (w.now < end) {
            while (w.ends[0].transport->bufferedAmount(channel) < 1024 * 1024)
                CHECK(w.ends[0].transport->sendBinary(channel, payload(next++, 64 * 1024), w.now) == SendError::None);
            w.run(5, [] { return false; });
            longest = std::max(longest, w.ends[0].transport->association().roundTrip());
            for (auto& [handle, c] : w.ends[1].channels) {
                for (const Buffer& b : c.messages) arrived += b.size();
                c.messages.clear();
            }
        }
    };
    go(1000);
    const size_t first = std::exchange(arrived, 0);
    longest = 0;
    go(8000);
    const double mbits = static_cast<double>(arrived) * 8 / 8000 / 1000;
    std::printf("bulk    %.0f %% lost: %.1f of 50 Mbit/s, %.1f in the first second, a round trip of %.0f ms at most\n",
                quality.loss * 100, mbits, static_cast<double>(first) * 8 / 1e6, longest);
    CHECK(mbits > 40);
    CHECK(longest < 100);
}

void goodEnd(uint32_t seed) {
    std::mt19937 rng(seed);
    SctpConfig config;
    config.random = [&] { return static_cast<uint32_t>(rng()); };
    SctpAssociation a(config), b(config);
    double now = 0;
    size_t messages = 0;
    bool closed[2] = {false, false};
    const auto turn = [&] {
        for (const Buffer& p : a.takePackets()) if (rng() % 5 != 0) b.receive(p, now);
        for (const Buffer& p : b.takePackets()) if (rng() % 5 != 0) a.receive(p, now);
        for (const SctpEvent& e : a.takeEvents()) closed[0] = closed[0] || e.type == SctpEvent::Type::Closed;
        for (const SctpEvent& e : b.takeEvents()) {
            closed[1] = closed[1] || e.type == SctpEvent::Type::Closed;
            if (e.type == SctpEvent::Type::Message) ++messages;
        }
        now += 10;
        a.tick(now);
        b.tick(now);
    };
    a.connect(now);
    b.connect(now);
    for (int i = 0; i < 5000 && !(a.established() && b.established()); ++i) turn();
    CHECK(a.established() && b.established());
    for (uint32_t i = 0; i < 50; ++i) CHECK(a.send(3, 53, payload(i, 3000), {}, now) == SctpSendResult::Ok);
    a.shutdown(now);
    for (int i = 0; i < 20000 && !(closed[0] && messages == 50); ++i) turn();
    CHECK(closed[0] && messages == 50);
}

void hostile(uint32_t seed) {
    World w(seed, {});
    ChannelInit init;
    init.label = "x";
    init.ordered = seed % 2 == 0;
    const ChannelHandle channel = w.ends[0].create(init, w.now);
    std::vector<Buffer> seenPackets;
    w.connect();
    for (uint32_t i = 0; i < 400; ++i) {
        w.ends[0].transport->sendBinary(channel, payload(i, 1 + (i * 131) % 4000), w.now);
        for (const World::Flying& f : w.flying) {
            if (seenPackets.size() < 2000) seenPackets.push_back(f.bytes);
        }
        w.run(2, [] { return false; });
        for (int k = 0; k < 4 && !seenPackets.empty(); ++k) {
            Buffer bytes = seenPackets[w.rng() % seenPackets.size()];
            const size_t from = k == 0 ? 0 : sctp::kHeaderSize;
            for (int m = 0; m < 3; ++m) bytes[from + w.rng() % (bytes.size() - from)] = static_cast<uint8_t>(w.rng());
            if (w.rng() % 4 == 0) bytes.resize(sctp::kHeaderSize + w.rng() % (bytes.size() - sctp::kHeaderSize));
            std::fill(bytes.begin() + 8, bytes.begin() + 12, uint8_t{0});
            const uint32_t crc = sctp::crc32c(bytes);
            for (size_t b = 0; b < 4; ++b) bytes[8 + b] = static_cast<uint8_t>(crc >> (8 * b));
            w.ends[w.rng() % 2].transport->receive(bytes, w.now);
        }
    }
    // Whether or not one of them ended it, both ends still answer calls.
    w.run(1000, [] { return false; });
    Buffer rubbish(300);
    for (int i = 0; i < 1000; ++i) {
        for (uint8_t& b : rubbish) b = static_cast<uint8_t>(w.rng());
        w.ends[0].transport->receive(ByteSpan(rubbish).first(w.rng() % rubbish.size()), w.now);
    }
}

JsepConfig jsepConfig(std::mt19937& rng) {
    const auto codec = [](uint8_t type, const char* name, uint32_t rate, uint32_t channels, const char* fmtp,
                          std::vector<std::string> feedback) {
        RtpCodec c;
        c.payloadType = type;
        c.name = name;
        c.clockRate = rate;
        c.channels = channels;
        c.fmtp = fmtp;
        c.feedback = std::move(feedback);
        return c;
    };
    JsepConfig config;
    config.audioCodecs = {codec(111, "opus", 48000, 2, "minptime=10;useinbandfec=1", {"transport-cc"}),
                          codec(0, "PCMU", 8000, 1, "", {})};
    config.videoCodecs = {
        codec(96, "VP8", 90000, 1, "", {"nack", "nack pli", "transport-cc"}), codec(97, "rtx", 90000, 1, "apt=96", {}),
        codec(102, "H264", 90000, 1, "level-asymmetry-allowed=1;packetization-mode=1;profile-level-id=42e01f", {"nack"}),
        codec(103, "rtx", 90000, 1, "apt=102", {})};
    config.audioExtensions = {{0, "urn:ietf:params:rtp-hdrext:sdes:mid", Direction::SendRecv}};
    config.videoExtensions = config.audioExtensions;
    config.fingerprints = {{"sha-256", std::vector<uint8_t>(32, 0xAB)}};
    config.random = [&rng] { return static_cast<uint32_t>(rng()); };
    return config;
}

void sdp(uint32_t seed) {
    std::mt19937 rng(seed);
    JsepSession session(jsepConfig(rng));
    session.addTrack(MediaKind::Audio, "mic", {"stream"});
    session.addTransceiver(MediaKind::Video, Direction::SendRecv, "cam", {"stream"}, {"q", "h", "f"});
    session.enableData();
    std::string text;
    CHECK(!session.createOffer(false, text));
    SessionDescription read;
    SdpError error;
    CHECK(parseSdp(text, read, error));
    CHECK(writeSdp(read) == text);
    CHECK(read.media.size() == 3 && read.bundles.size() == 1 && read.bundles[0].size() == 3);
    CHECK(read.media[1].simulcastSend.size() == 3 && read.media[1].codecs[1].repeats() == uint8_t{96});
    CHECK(read.media[2].sctpPort == uint16_t{5000});

    const auto candidate = parseCandidate("candidate:1 1 UDP 2122 192.0.2.1 5000 typ srflx raddr 10.0.0.1 rport 9 ufrag ab+c");
    CHECK(candidate && candidate->protocol == "udp" && candidate->relatedPort == 9 && candidate->ufrag == "ab+c");
    CHECK(parseCandidate(writeCandidate(*candidate)));
    for (const char* bad : {"", "candidate:", "candidate:1 1 udp 1 1.2.3.4 70000 typ host", "candidate:1 1 udp 1 1.2.3.4 1 host"}) {
        CHECK(!parseCandidate(bad));
    }
    for (const char* bad : {"", "v=1\r\n", "v=0\r\nm=audio x UDP/TLS/RTP/SAVPF 0\r\n", "v=0\r\nm=audio 9 UDP/TLS/RTP/SAVPF 300\r\n",
                            "v=0\r\na=fingerprint:sha-256 AB:CD\r\n", "v=0\r\nnonsense\r\n"}) {
        CHECK(!parseSdp(bad, read, error) && !error.message.empty());
    }
    for (int i = 0; i < 2000; ++i) {
        std::string damaged = text;
        for (int k = 0; k < 4; ++k) damaged[rng() % damaged.size()] = static_cast<char>(rng() % 256);
        if (i % 3 == 0) damaged.resize(rng() % damaged.size());
        std::mt19937 other(seed + 1);
        JsepSession peer(jsepConfig(other));
        if (peer.setRemote(SdpType::Offer, damaged).error) continue;
        CHECK(!peer.setLocal(std::nullopt, "").error);
    }
}

/// Offers from `a` and lets `b` answer.
void negotiate(JsepSession& a, JsepSession& b) {
    CHECK(!a.setLocal(std::nullopt, "").error);
    CHECK(!b.setRemote(SdpType::Offer, a.pendingLocal()->sdp).error);
    CHECK(!b.setLocal(std::nullopt, "").error);
    const JsepResult r = a.setRemote(SdpType::Answer, b.currentLocal()->sdp);
    if (r.error) std::printf("%s (line %d)\n", r.error.message.c_str(), r.error.line);
    CHECK(!r.error);
    CHECK(a.state() == SignalingState::Stable && b.state() == SignalingState::Stable);
}

void jsep(uint32_t seed) {
    std::mt19937 rng(seed);
    JsepSession a(jsepConfig(rng)), b(jsepConfig(rng));
    CHECK(!a.negotiationNeeded());
    a.addTrack(MediaKind::Audio, "mic", {"s"});
    const uint32_t video = a.addTrack(MediaKind::Video, "cam", {"s"});
    a.enableData();
    CHECK(a.negotiationNeeded());
    b.addTrack(MediaKind::Audio, "their mic", {"t"});

    CHECK(!a.setLocal(std::nullopt, "").error);
    CHECK(a.transports().size() == 3 && a.transports()[0].controlling);
    IceCandidate found;
    found.foundation = "1";
    found.address = "192.0.2.7";
    found.port = 4242;
    a.addLocalCandidate(a.transports()[0].id, found);
    const JsepResult offered = b.setRemote(SdpType::Offer, a.pendingLocal()->sdp);
    CHECK(!offered.error && offered.tracks.size() == 2 && offered.tracks[0].streams == std::vector<std::string>{"s"});
    CHECK(b.transceivers().size() == 2);  // its own took the audio section
    CHECK(!b.setLocal(std::nullopt, "").error);
    const JsepResult answered = a.setRemote(SdpType::Answer, b.currentLocal()->sdp);
    CHECK(!answered.error && answered.tracks.size() == 1);

    // Everything is over one transport, and the two ends agree about it.
    CHECK(a.transports().size() == 1 && b.transports().size() == 1);
    const TransportPlan ta = a.transports()[0], tb = b.transports()[0];
    CHECK(ta.mids.size() == 3 && ta.local == tb.remote && ta.remote == tb.local);
    CHECK(ta.controlling && !tb.controlling && ta.role == DtlsSetup::Passive && tb.role == DtlsSetup::Active);
    CHECK(tb.remoteCandidates.size() == 1 && tb.remoteCandidates[0].port == 4242);
    CHECK(a.sctp() && b.sctp() && b.sctp()->remoteMaxMessageSize == 256 * 1024);
    CHECK(a.media().size() == 2 && a.media()[0].direction == Direction::SendRecv);
    CHECK(a.media()[1].direction == Direction::SendOnly && b.media()[1].direction == Direction::RecvOnly);
    CHECK(!a.negotiationNeeded() && !b.negotiationNeeded());

    std::optional<uint32_t> transport;
    CHECK(!b.addRemoteCandidate("candidate:2 1 udp 5 192.0.2.8 1 typ host", "0", std::nullopt, ta.local.ufrag, transport));
    CHECK(transport == tb.id && b.transports()[0].remoteCandidates.size() == 2);
    CHECK(b.currentRemote()->sdp.find("192.0.2.8") != std::string::npos);
    CHECK(b.addRemoteCandidate("candidate:2 1 udp 5 192.0.2.8 1 typ host", "0", std::nullopt, "else", transport));

    // Both offer at once: the polite one takes its own back and offers again.
    b.addTrack(MediaKind::Video, "their cam", {"t"});
    CHECK(b.negotiationNeeded());
    a.addTransceiver(MediaKind::Audio, Direction::SendOnly, "second", {"s"});
    CHECK(!a.setLocal(std::nullopt, "").error && !b.setLocal(std::nullopt, "").error);
    CHECK(b.setRemote(SdpType::Answer, "v=0\r\n").error);
    const JsepResult glare = b.setRemote(SdpType::Offer, a.pendingLocal()->sdp);
    CHECK(!glare.error && glare.rolledBack && b.state() == SignalingState::HaveRemoteOffer);
    CHECK(!b.setLocal(std::nullopt, "").error);
    CHECK(!a.setRemote(SdpType::Answer, b.currentLocal()->sdp).error);
    if (b.negotiationNeeded()) negotiate(b, a);
    CHECK(!a.negotiationNeeded() && !b.negotiationNeeded());
    CHECK(a.transports().size() == 1 && a.transports()[0].id == ta.id && a.transports()[0].local == ta.local);
    CHECK(a.transports()[0].role == ta.role && a.media().size() == 3);

    // Rolling back leaves no trace.
    const std::string before = b.currentLocal()->sdp;
    a.addTransceiver(MediaKind::Video, Direction::SendRecv, "third", {});
    std::string offer;
    CHECK(!a.createOffer(false, offer));
    CHECK(!a.setLocal(SdpType::Offer, offer).error);
    const size_t count = b.transceivers().size();
    CHECK(!b.setRemote(SdpType::Offer, offer).error && b.transceivers().size() == count + 1);
    CHECK(!b.setRemote(SdpType::Rollback, "").error && b.transceivers().size() == count);
    CHECK(b.state() == SignalingState::Stable && b.currentLocal()->sdp == before);
    CHECK(!a.setLocal(SdpType::Rollback, "").error && a.negotiationNeeded());
    CHECK(a.setLocal(SdpType::Rollback, "").error.kind == JsepError::Kind::InvalidState);
    CHECK(a.setLocal(SdpType::Offer, offer).error.kind == JsepError::Kind::InvalidModification);
    negotiate(a, b);

    // A stopped section is refused, and used again by the next of its need.
    a.stop(video);
    CHECK(a.negotiationNeeded());
    negotiate(a, b);
    CHECK(a.transceiver(video) == nullptr && !a.negotiationNeeded());
    const auto sections = [](const std::string& text) {
        SessionDescription d;
        SdpError error;
        CHECK(parseSdp(text, d, error));
        return d.media.size();
    };
    const size_t lines = sections(a.currentLocal()->sdp);
    a.addTransceiver(MediaKind::Video, Direction::SendRecv, "fourth", {});
    negotiate(b, a);
    negotiate(a, b);
    CHECK(sections(a.currentLocal()->sdp) == lines && !a.negotiationNeeded());

    const IceParameters old = a.transports()[0].local;
    a.restartIce();
    CHECK(a.negotiationNeeded());
    negotiate(a, b);
    CHECK(!a.negotiationNeeded() && !(a.transports()[0].local == old));
    CHECK(a.transports()[0].local == b.transports()[0].remote && b.transports()[0].local == a.transports()[0].remote);
}

/// `text` as one that receives simulcast would have written it.
std::string takes(const std::string& text, const std::string& list, const std::vector<std::string>& rids) {
    SessionDescription d;
    SdpError error;
    CHECK(parseSdp(text, d, error));
    std::string lines;
    for (const std::string& rid : rids) lines += "a=rid:" + rid + " recv\r\n";
    CHECK(parseSdp(writeSdp(d) + lines + "a=simulcast:recv " + list + "\r\n", d, error));
    return writeSdp(d);
}

void simulcast(uint32_t seed) {
    using Rids = std::vector<std::string>;
    std::mt19937 rng(seed);
    const auto sent = [](const JsepSession& s) { return s.media().at(0).sendRids; };
    const auto said = [](const std::string& text) {
        SessionDescription d;
        SdpError error;
        CHECK(parseSdp(text, d, error));
        Rids rids;
        for (const auto& choices : d.media.at(0).simulcastSend) rids.push_back(choices.at(0));
        return rids;
    };
    const auto offerTo = [&](JsepSession& a, JsepSession& b, const std::string& list, const Rids& rids) {
        CHECK(!a.setLocal(std::nullopt, "").error);
        CHECK(!b.setRemote(SdpType::Offer, a.pendingLocal()->sdp).error);
        CHECK(!b.setLocal(std::nullopt, "").error);
        const std::string answer = b.currentLocal()->sdp;
        CHECK(!a.setRemote(SdpType::Answer, rids.empty() ? answer : takes(answer, list, rids)).error);
    };
    {
        // The answer takes less, and in another order. What it left out stays out.
        JsepSession a(jsepConfig(rng)), b(jsepConfig(rng));
        a.addTransceiver(MediaKind::Video, Direction::SendOnly, "cam", {"s"}, {"q", "h", "f"});
        offerTo(a, b, "f;q", {"f", "q"});
        CHECK((sent(a) == Rids{"q", "f"}));
        offerTo(a, b, "q;h;f", {"q", "h", "f"});
        CHECK((sent(a) == Rids{"q", "f"} && said(a.currentLocal()->sdp) == Rids{"q", "f"}));
        offerTo(a, b, "f", {"f"});
        CHECK((sent(a) == Rids{"f"}));
        offerTo(a, b, "f", {"f"});
        CHECK((sent(a) == Rids{"f"} && said(a.currentLocal()->sdp) == Rids{"f"}));
        offerTo(a, b, "", {});
        CHECK(sent(a).empty() && a.transceivers().at(0).sendRids.empty());
    }
    {
        // The offer asks for it, as a server's does; one name twice, and with alternatives.
        JsepSession server(jsepConfig(rng)), a(jsepConfig(rng));
        server.addTransceiver(MediaKind::Video, Direction::RecvOnly, "", {});
        a.addTrack(MediaKind::Video, "cam", {"s"});
        CHECK(!server.setLocal(std::nullopt, "").error);
        const std::string offer = takes(server.pendingLocal()->sdp, "l,x;m;l", {"l", "x", "m"});
        CHECK(!a.setRemote(SdpType::Offer, offer).error);
        CHECK((a.transceivers().size() == 1 && a.transceivers()[0].sendRids == Rids{"l", "m"}));
        CHECK(!a.setRemote(SdpType::Rollback, "").error && a.transceivers().at(0).sendRids.empty());
        CHECK(!a.setRemote(SdpType::Offer, offer).error && !a.setLocal(std::nullopt, "").error);
        CHECK((sent(a) == Rids{"l", "m"} && said(a.currentLocal()->sdp) == Rids{"l", "m"}));
        CHECK(!server.setRemote(SdpType::Answer, a.currentLocal()->sdp).error);
    }
}

void codecs(uint32_t seed) {
    std::mt19937 rng(seed);
    const auto has = [](const std::vector<RtpCodec>& all, const char* name) {
        return std::any_of(all.begin(), all.end(), [&](const RtpCodec& c) { return c.isNamed(name); });
    };
    JsepConfig config = jsepConfig(rng);
    RtpCodec av1;
    av1.payloadType = 45;
    av1.name = "AV1";
    av1.clockRate = 90000;
    av1.receiveOnly = true;
    config.videoCodecs.push_back(av1);
    {
        // What is only received is offered to be sent to us, and not sent.
        JsepSession a(config), b(config);
        a.addTrack(MediaKind::Video, "cam", {"s"});
        b.addTrack(MediaKind::Video, "their cam", {"t"});
        negotiate(a, b);
        for (const JsepSession* s : {&a, &b}) {
            const auto plan = s->media().at(0);
            CHECK(has(plan.receiveCodecs, "AV1") && !has(plan.sendCodecs, "AV1") && has(plan.sendCodecs, "H264"));
        }
        JsepSession c(config);
        c.addTransceiver(MediaKind::Video, Direction::SendOnly, "cam", {"s"}, {});
        std::string text;
        CHECK(!c.createOffer(false, text));
        CHECK(text.find("AV1") == std::string::npos && text.find("H264") != std::string::npos);
    }
    {
        // Without level-asymmetry-allowed the lower level of the two holds.
        JsepConfig low = config, high = config;
        low.videoCodecs[2].fmtp = "packetization-mode=1;profile-level-id=42e00d";
        high.videoCodecs[2].fmtp = "packetization-mode=1;profile-level-id=42e01f";
        JsepSession a(low), b(high);
        a.addTrack(MediaKind::Video, "cam", {"s"});
        negotiate(a, b);
        CHECK(b.currentLocal()->sdp.find("profile-level-id=42e00d") != std::string::npos);
    }
}

struct Part {
    const char* name;
    void (*run)(uint32_t seed);
    uint32_t seeds;
};
constexpr Part kParts[] = {
    {"channels", channels, 12}, {"bulk", bulk, 3},{"shutdown", goodEnd, 8}, {"hostile", hostile, 20}, {"sdp", sdp, 2}, {"jsep", jsep, 4},
    {"simulcast", simulcast, 2}, {"codecs", codecs, 1}};

}  // namespace

int main(int argc, char** argv) {
    CHECK(sctp::crc32c(ByteSpan(reinterpret_cast<const uint8_t*>("123456789"), 9)) == 0xE3069283u);
    int runs = 0;
    for (const Part& part : kParts) {
        if (argc > 1 && std::strcmp(argv[1], part.name) != 0) continue;
        for (uint32_t seed = 0; seed < part.seeds; ++seed) {
            if (argc > 2 && std::strtoul(argv[2], nullptr, 10) != seed) continue;
            gWhere = std::string(part.name) + " " + std::to_string(seed);
            part.run(seed);
            ++runs;
        }
    }
    if (runs == 0) {
        std::printf("no such part\n");
        return 2;
    }
    std::printf("%d runs, all as they should be\n", runs);
    return 0;
}
