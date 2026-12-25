// A call over a bad network, two ends of it in one process. The network is made
// up (bad_network.h), the clock jumps, and the encoder is a model: pictures of
// the size it is told, each of which says which one it needs. So what is shown
// can be counted, and a picture that was given without the one it needs is seen.
//
//   survives      loss, bursts of it, delay, jitter and a narrow path, by numbers
//   adapts        the path gets narrow and wide again, and is gone for a while
//   layers        temporal layers under loss
//   simulcast     three sizes, of which a narrow path carries the smallest
//   together      sound waits for pictures that take longer
//   taps          pictures through somebody else's hands, who keeps some
//   transport     the same through ICE, DTLS and SRTP, and on while ICE restarts
//   glare         both ends offer at random, and agree in the end
//
//   bro_rtc_call_test [part]    a part by its name, or all of them

#include "bad_network.h"

#include "net/rtc/media/call_media.h"
#include "net/rtc/media/frame_buffer.h"
#include "net/rtc/media/frame_tap.h"
#include "net/rtc/session/jsep.h"
#include "net/rtc/transport/peer_transport.h"

#include <algorithm>
#include <array>
#include <cstdio>
#include <cstdlib>
#include <deque>
#include <functional>
#include <limits>
#include <map>
#include <memory>
#include <random>
#include <set>
#include <string>
#include <utility>
#include <vector>

using namespace bro::net;
using namespace bro::net::rtc;
using bro::net::test::BadPath;
using bro::net::test::PathLimits;

namespace {

std::string gWhere;

[[noreturn]] void broken(const std::string& promise, const std::string& how) {
    std::printf("BROKEN  %s: %s\n        in %s\n", promise.c_str(), how.c_str(), gWhere.c_str());
    std::fflush(stdout);
    std::_Exit(1);
}
#define PROMISE(name, cond, how) do { if (!(cond)) broken(name, how); } while (0)

constexpr Micros kMs = 1'000, kSec = 1'000'000;
constexpr Micros kNever = std::numeric_limits<Micros>::max();
constexpr uint32_t kSound = 1, kPicture = 2;   // transceivers
constexpr size_t kUdp = 28;

double ms(Micros t) { return static_cast<double>(t) / 1000.0; }

RtpCodec codec(uint8_t type, const char* name, uint32_t rate, uint32_t channels, const char* fmtp, std::vector<std::string> feedback) {
    RtpCodec c;
    c.payloadType = type;
    c.name = name;
    c.clockRate = rate;
    c.channels = channels;
    c.fmtp = fmtp;
    c.feedback = std::move(feedback);
    return c;
}
std::vector<RtpCodec> soundCodecs() {
    return {codec(111, "opus", 48000, 2, "useinbandfec=1", {"transport-cc"}), codec(63, "red", 48000, 2, "111/111", {})};
}
std::vector<RtpCodec> pictureCodecs() {
    return {codec(96, "VP8", 90000, 1, "", {"ccm fir", "nack", "nack pli", "transport-cc"}), codec(97, "rtx", 90000, 1, "apt=96", {}),
            codec(118, "flexfec-03", 90000, 1, "repair-window=10000000", {})};
}

// --- Who receives ---

struct Shown {
    Micros captured, at;
    size_t bytes;
};

class PictureSink final : public MediaSink {
public:
    std::vector<Shown> shown;
    Micros extra = 0, slower = 0;   // the second: as if the decoder took so long
    FrameBuffer buffer{VideoPayload::Vp8};

    void packet(const RtpCodec&, const RtpPacket& p, Micros now) override { buffer.insert(p, now); }
    void tick(Micros now) override {
        while (const auto whole = buffer.next(now)) {
            const uint8_t* const b = whole->bytes.data();
            PROMISE("survives", whole->bytes.size() >= 17, "a picture came out short");
            const uint32_t number = wire::get32(b + 9), needs = wire::get32(b + 13);
            PROMISE("survives", whole->key == (b[0] == 0), "a key picture is not taken for one");
            PROMISE("survives", whole->key || had_.contains(needs),
                    "picture " + std::to_string(number) + " was given without " + std::to_string(needs));
            if (whole->key) had_.clear();
            had_.insert(number);
            shown.push_back({static_cast<Micros>(wire::get64(b + 1)), now, whole->bytes.size()});
        }
    }
    Micros wake() const override { return buffer.wake(); }
    bool wantsKeyFrame(Micros now) override { return buffer.wantsKeyFrame(now); }
    std::optional<Timing> timing() const override {
        const auto newest = buffer.newest();
        const auto at = newest ? buffer.dueOf(*newest) : std::nullopt;
        if (!at) return std::nullopt;
        return Timing{*newest, *at + slower};
    }
    void waitLonger(Micros e) override {
        extra = e;
        buffer.waitLonger(e);
    }

private:
    std::set<uint32_t> had_;
};

class SoundSink final : public MediaSink {
public:
    static constexpr Micros kWait = 20 * kMs;
    std::map<uint32_t, Shown> came;   // by the packet's number
    Micros extra = 0, least = kNever;
    uint32_t newest = 0;

    void packet(const RtpCodec& c, const RtpPacket& p, Micros now) override {
        PROMISE("survives", c.isNamed("opus") && p.payload.size() >= 12, "sound came as something else");
        const uint32_t number = wire::get32(p.payload.data());
        const auto captured = static_cast<Micros>(wire::get64(p.payload.data() + 4));
        PROMISE("survives", came.emplace(number, Shown{captured, now, p.payload.size()}).second, "sound came twice");
        least = std::min(least, now - captured);
        if (came.size() > 1 && number < came.rbegin()->first) return;
        newest = p.timestamp;
        due_ = captured;
    }
    void tick(Micros) override {}
    Micros wake() const override { return kNever; }
    std::optional<Timing> timing() const override {
        if (came.empty()) return std::nullopt;
        return Timing{newest, due_ + least + kWait};
    }
    void waitLonger(Micros e) override { extra = e; }

private:
    Micros due_ = 0;
};

/// Packets that nobody looks into.
class NoSink final : public MediaSink {
public:
    void packet(const RtpCodec&, const RtpPacket&, Micros) override {}
    void tick(Micros) override {}
    Micros wake() const override { return kNever; }
};

// --- Who sends ---

/// Pictures of the size that is asked for, 30 a second, as an encoder would:
/// a key picture is large, and those after it make up for it.
struct ModelEncoder {
    struct One {
        bool needKey = true;
        double debt = 0;
        int place = 0;
        std::array<uint32_t, 3> last{};   // picture of each temporal layer
        uint64_t pictures = 0, keys = 0;
    };
    std::vector<One> each;
    uint32_t number = 0;
    uint64_t skipped = 0;

    template <typename Send>
    void picture(SendAdvice& advice, Micros now, std::mt19937& random, const Send& send) {
        if (!advice.ready) return;
        if (advice.behind) {
            ++skipped;
            return;
        }
        const std::vector<EncodingSettings> settings = advice.encodings();
        each.resize(settings.size());
        const uint32_t keys = advice.keyFrames.exchange(0);
        for (size_t i = 0; i < each.size(); ++i) {
            One& one = each[i];
            one.needKey = one.needKey || (keys >> i & 1);
            const int kbps = advice.kbps[i];
            advice.widths[i] = static_cast<int>(1280 / settings[i].scaleDown);
            advice.heights[i] = static_cast<int>(720 / settings[i].scaleDown);
            if (kbps <= 0) {
                one.needKey = true;
                continue;
            }
            EncodedFrame f;
            f.codec = "VP8";
            f.timestampUs = now;
            f.key = std::exchange(one.needKey, false);
            f.encoding = static_cast<uint8_t>(i);
            if (f.key) one.place = 0;
            ++number;
            // The pattern 0 2 1 2, or none.
            uint32_t needs = one.last[0];
            f.layers.temporalCount = static_cast<uint8_t>(settings[i].temporalLayers);
            if (settings[i].temporalLayers == 3) {
                static constexpr uint8_t kLayer[] = {0, 2, 1, 2};
                f.layers.temporal = kLayer[one.place];
                f.layers.sync = one.place == 1 || one.place == 2;
                if (one.place == 3) needs = one.last[1];
                one.place = (one.place + 1) % 4;
            }
            one.last[f.layers.temporal] = number;

            const double usual = kbps * 1000.0 / 8 / 30;
            double size = usual * std::uniform_real_distribution<double>(0.8, 1.2)(random);
            size = f.key ? size * 4 : size - std::min(one.debt * 0.1, usual * 0.5);
            one.debt = std::max(0.0, one.debt + size - usual);
            f.bytes.assign(std::max<size_t>(static_cast<size_t>(size), 24), static_cast<uint8_t>(number));
            f.bytes[0] = f.key ? 0 : 1;
            wire::put64(f.bytes.data() + 1, static_cast<uint64_t>(now));
            wire::put32(f.bytes.data() + 9, number);
            wire::put32(f.bytes.data() + 13, needs);
            ++one.pictures;
            one.keys += f.key ? 1 : 0;
            send(std::move(f));
        }
    }
};

// --- The call ---

struct End {
    std::unique_ptr<CallMedia> media;
    std::unique_ptr<PeerTransport> transport;   // only in "transport"
    NetAddress address;
    BadPath path;                               // from here to the other
    std::vector<LinkMedia> what;
};

struct Call {
    std::mt19937 random{11};
    Micros now = kSec;
    std::multimap<Micros, std::function<void()>> events;
    End ends[2];
    std::shared_ptr<SendAdvice> soundAdvice = std::make_shared<SendAdvice>(), pictureAdvice = std::make_shared<SendAdvice>();
    std::shared_ptr<PictureSink> pictures = std::make_shared<PictureSink>();
    std::shared_ptr<SoundSink> sounds = std::make_shared<SoundSink>();
    ModelEncoder encoder;
    std::map<std::string, uint64_t> bytesOfRid;
    uint32_t spoken = 0;
    Micros nextPicture = 0, nextSound = 0;

    explicit Call(const PathLimits& limits, std::vector<EncodingSettings> encodings = {}, bool overTransport = false,
                  std::shared_ptr<MediaSink> instead = nullptr) {
        ends[0].path.limits = ends[1].path.limits = limits;
        // Both ways are as bad: the reports suffer too.
        pictureAdvice->setEncodings(encodings);
        for (int i = 0; i < 2; ++i) {
            CallMediaConfig config;
            config.cname = i == 0 ? "a" : "b";
            config.unixMicrosAtZero = 1'700'000'000 * kSec;
            CallMedia::Callbacks c;
            c.sendRtp = [this, i](ByteView p) {
                if (const auto parsed = RtpPacket::parse(p); parsed && i == 0)
                    if (const auto rid = parsed->extension(4)) bytesOfRid[std::string(rid->begin(), rid->end())] += p.size();
                if (ends[i].transport) return ends[i].transport->sendRtp(p, now);
                fly(i, p, false);
                return true;
            };
            c.sendRtcp = [this, i](ByteView p) {
                if (ends[i].transport) return ends[i].transport->sendRtcp(p);
                fly(i, p, true);
                return true;
            };
            c.resend = [](uint32_t, uint16_t) { return false; };
            c.now = [this] { return now; };
            ends[i].media = std::make_unique<CallMedia>(std::move(config), std::move(c));

            LinkMedia sound, picture;
            sound.transceiver = kSound;
            sound.mid = "0";
            sound.kind = MediaKind::Audio;
            sound.sendCodecs = sound.receiveCodecs = soundCodecs();
            picture.transceiver = kPicture;
            picture.mid = "1";
            picture.kind = MediaKind::Video;
            picture.sendCodecs = picture.receiveCodecs = pictureCodecs();
            for (LinkMedia* m : {&sound, &picture}) {
                m->direction = i == 0 ? Direction::SendOnly : Direction::RecvOnly;
                m->extensions = {1, 4, 5, 3};
                m->cname = config.cname;
                m->remoteSsrcs.push_back({m == &sound ? 100u : 200u, "a"});
            }
            sound.ssrc = 100;
            picture.ssrc = 200;
            picture.rtxSsrc = 201;
            picture.fecSsrc = 202;
            picture.remoteSsrcs.push_back({201, "a"});
            picture.remoteSsrcs.push_back({202, "a"});
            picture.remoteSsrcGroups = {{"FID", {200, 201}}, {"FEC-FR", {200, 202}}};
            for (const EncodingSettings& e : encodings)
                if (!e.rid.empty()) picture.sendRids.push_back(e.rid);
            if (i == 0) {
                sound.advice = soundAdvice;
                picture.advice = pictureAdvice;
            } else {
                sound.sink = sounds;
                if (instead) picture.sink = instead;
                else picture.sink = pictures;
            }
            ends[i].what = {std::move(sound), std::move(picture)};
            ends[i].media->setMedia(ends[i].what, now);
            if (!overTransport) ends[i].media->setConnected(true, now);
        }
    }
    Call(const Call&) = delete;

    void fly(int from, ByteView p, bool rtcp) {
        const auto at = ends[from].path.pass(p.size() + kUdp + 10, now, random);
        if (!at) return;
        events.emplace(*at, [this, to = 1 - from, rtcp, copy = ByteBuffer(p.begin(), p.end())] {
            if (rtcp) ends[to].media->receiveRtcp(copy, now);
            else ends[to].media->receiveRtp(copy, now);
        });
    }

    void capture() {
        CallMedia& media = *ends[0].media;
        if (now >= nextSound) {
            nextSound = std::max(nextSound + 20 * kMs, now);
            if (soundAdvice->ready && soundAdvice->kbps[0] > 0) {
                EncodedFrame f;
                f.codec = "opus";
                f.key = true;
                f.timestampUs = now;
                f.bytes.assign(static_cast<size_t>(std::max(soundAdvice->kbps[0] * 5 / 2, 12)), uint8_t{7});
                wire::put32(f.bytes.data(), spoken++);
                wire::put64(f.bytes.data() + 4, static_cast<uint64_t>(now));
                media.sendFrame(kSound, std::move(f), now);
            }
        }
        if (now < nextPicture) return;
        nextPicture = std::max(nextPicture + 33'333, now);
        encoder.picture(*pictureAdvice, now, random, [&](EncodedFrame f) { media.sendFrame(kPicture, std::move(f), now); });
    }

    void run(Micros length) { runUntil(length, [] { return false; }); }
    bool runUntil(Micros most, const std::function<bool()>& done) {
        const Micros end = now + most;
        for (Micros step = now + kMs; step <= end; step += kMs) {
            while (!events.empty() && events.begin()->first <= step) {
                now = std::max(now, events.begin()->first);
                const auto what = std::move(events.begin()->second);
                events.erase(events.begin());
                what();
            }
            now = step;
            capture();
            for (End& e : ends) {
                if (e.transport && e.transport->wake() <= now) e.transport->tick(now);
                if (e.media->wake() <= now) e.media->tick(now);
            }
            if (done()) return true;
        }
        return done();
    }

    struct Numbers {
        double kbps = 0, fps = 0, usual = 0, late = 0, gap = 0;   // ms: the middle and the 95th of 100, the longest without a picture
        double silent = 0;                                       // of 1: sound that never came, or 400 ms after it could
        std::string text() const {
            char out[200];
            std::snprintf(out, sizeof out, "%.0f kbit/s, %.1f pictures/s, delay %.0f ms (95 of 100 under %.0f), longest gap %.0f ms, %.2f %% of the sound missing",
                          kbps, fps, usual, late, gap, 100 * silent);
            return out;
        }
    };
    /// Of what was captured from `from` to `to`.
    Numbers numbers(Micros from, Micros to) const {
        Numbers n;
        std::vector<double> delays;
        double bytes = 0;
        Micros last = from;
        for (const Shown& s : pictures->shown) {
            if (s.at >= from && s.at <= to) {
                n.gap = std::max(n.gap, ms(s.at - last));
                last = s.at;
            }
            if (s.captured < from || s.captured > to) continue;
            delays.push_back(ms(s.at - s.captured));
            bytes += static_cast<double>(s.bytes);
        }
        n.gap = std::max(n.gap, ms(to - last));
        const double seconds = static_cast<double>(to - from) / 1e6;
        n.kbps = bytes * 8 / 1000 / seconds;
        n.fps = static_cast<double>(delays.size()) / seconds;
        if (!delays.empty()) {
            std::sort(delays.begin(), delays.end());
            n.usual = delays[delays.size() / 2];
            n.late = delays[delays.size() * 95 / 100];
        }
        int came = 0;
        for (const auto& [number, s] : sounds->came)
            came += s.captured >= from && s.captured < to && s.at - s.captured < sounds->least + 400 * kMs ? 1 : 0;
        n.silent = std::max(0.0, 1 - came / (seconds * 50));
        return n;
    }
};

// --- The parts ---

struct Condition {
    const char* name;
    PathLimits path;
    // At least so many kbit/s and pictures, at most so many ms and so much silence.
    double kbps, fps, late, gap, silent;
};

void survives() {
    PathLimits good, lossy, bursts, far, uneven, narrow, all;
    lossy.loss = 0.05;
    bursts.loss = 0.05;
    bursts.burst = 5;
    far.delay = 200 * kMs;
    far.loss = 0.03;
    uneven.jitter = 40 * kMs;
    narrow.kbps = 500;
    all.loss = 0.02;
    all.delay = 60 * kMs;
    all.jitter = 20 * kMs;
    all.kbps = 1000;
    const std::vector<Condition> conditions = {
        {"a good path", good, 1800, 29, 120, 150, 0.001},
        {"5 % lost", lossy, 1000, 27, 250, 600, 0.015},
        {"5 % lost, 5 at a time", bursts, 700, 25, 350, 1000, 0.04},
        {"200 ms away, 3 % lost", far, 700, 24, 850, 1300, 0.02},
        {"up to 40 ms of jitter", uneven, 300, 25, 250, 600, 0.01},
        {"500 kbit/s", narrow, 220, 22, 400, 1000, 0.03},
        {"1000 kbit/s, 60 ms, 20 ms of jitter, 2 % lost", all, 300, 22, 500, 1000, 0.03},
    };
    for (const Condition& c : conditions) {
        gWhere = std::string("survives, ") + c.name;
        Call call(c.path);
        const Micros began = call.now;
        call.run(15 * kSec);
        call.ends[1].path.silent = 0;
        call.run(46 * kSec);
        const Call::Numbers n = call.numbers(began + 15 * kSec, began + 60 * kSec);
        // Little goes back, so a burst there lasts long, and while it does
        // nothing can be asked for. (Report times are random: no two runs have
        // the same bursts.) After it there is time for one more asking, a round
        // trip, and a key picture of which a part is lost again.
        const double unheard = ms(call.ends[1].path.silent);
        std::printf("        %-46s %s; nothing came back for %.0f ms\n", c.name, n.text().c_str(), unheard);
        PROMISE("survives", n.kbps >= c.kbps, "too little gets through");
        PROMISE("survives", c.path.kbps == 0 || n.kbps <= c.path.kbps, "more than there can be");
        PROMISE("survives", n.fps >= c.fps, "too few pictures");
        PROMISE("survives", n.late <= c.late, "they come too late");
        PROMISE("survives", n.gap <= std::max(c.gap, unheard + 500 + 2 * ms(c.path.delay)), "it stands still too long");
        PROMISE("survives", n.silent <= c.silent, "too much sound is missing");

        std::vector<StatRow> rows;
        call.ends[0].media->stats(rows, "T1");
        call.ends[1].media->stats(rows, "T1");
        const auto value = [&](const char* type, const char* kind, const char* name) {
            for (const StatRow& r : rows) {
                if (r.type != type) continue;
                bool of = false;
                for (const auto& [key, v] : r.values)
                    if (key == "kind") of = std::get<std::string>(v) == kind;
                for (const auto& [key, v] : r.values)
                    if (of && key == name && std::holds_alternative<double>(v)) return std::get<double>(v);
            }
            broken("survives", std::string("getStats() has no ") + name + " in " + type);
        };
        PROMISE("survives", value("inbound-rtp", "video", "packetsReceived") <= value("outbound-rtp", "video", "packetsSent"), "more came than went");
        if (c.path.loss > 0 && c.path.delay < 100 * kMs)
            PROMISE("survives", value("outbound-rtp", "video", "retransmittedPacketsSent") > 0 &&
                                    value("inbound-rtp", "video", "retransmittedPacketsReceived") > 0, "nothing was sent again");
        if (c.path.delay >= 200 * kMs)
            PROMISE("survives", value("outbound-rtp", "video", "fecPacketsSent") > 0, "there were no repair packets");
    }
}

void adapts() {
    PathLimits wide;
    wide.kbps = 3000;
    Call call(wide);
    call.run(20 * kSec);
    const Micros narrowed = call.now;
    const Call::Numbers before = call.numbers(narrowed - 5 * kSec, narrowed);
    call.ends[0].path.limits.kbps = 400;
    call.run(20 * kSec);
    const Micros widened = call.now;
    const Call::Numbers during = call.numbers(narrowed + 5 * kSec, widened - kSec);
    call.ends[0].path.limits.kbps = 3000;
    call.run(25 * kSec);
    const Micros end = call.now;
    const Call::Numbers after = call.numbers(end - 6 * kSec, end - kSec);
    std::printf("        %-46s %s\n", "3000 kbit/s", before.text().c_str());
    std::printf("        %-46s %s\n", "then 400", during.text().c_str());
    std::printf("        %-46s %s\n", "and 3000 again", after.text().c_str());
    PROMISE("adapts", before.kbps > 1200, "a wide path is not used");
    PROMISE("adapts", during.kbps > 150 && during.kbps < 400 && during.late < 450 && during.fps > 20, "a narrow path is not kept to");
    PROMISE("adapts", after.kbps > 1000, "it does not come back up");

    for (End& e : call.ends) e.path.limits.cut = true;
    call.run(3 * kSec);
    for (End& e : call.ends) e.path.limits.cut = false;
    const Micros back = call.now;
    const size_t had = call.pictures->shown.size();
    PROMISE("adapts", call.runUntil(4 * kSec, [&] { return call.pictures->shown.size() > had + 30; }), "it does not go on after 3 s without a network");
    std::printf("        %-46s goes on after %.0f ms\n", "3 s without a network", ms(call.pictures->shown[had].at - back));
}

void layers() {
    PathLimits lossy;
    lossy.loss = 0.08;
    lossy.delay = 40 * kMs;
    EncodingSettings three;
    three.temporalLayers = 3;
    Call call(lossy, {three});
    const Micros began = call.now;
    call.run(41 * kSec);
    // (That each has what it needs is seen to where they come out.)
    const Call::Numbers n = call.numbers(began + 10 * kSec, began + 40 * kSec);
    std::printf("        %-46s %s\n", "three temporal layers, 8 % lost", n.text().c_str());
    PROMISE("layers", n.fps > 22 && n.gap < 1000, "too few pictures");
    PROMISE("layers", call.encoder.each[0].keys < 12, std::to_string(call.encoder.each[0].keys) + " key pictures");
}

void simulcast() {
    std::vector<EncodingSettings> three(3);
    const char* const rids[] = {"q", "h", "f"};
    for (size_t i = 0; i < 3; ++i) {
        three[i].rid = rids[i];
        three[i].scaleDown = i == 0 ? 4 : i == 1 ? 2 : 1;
    }
    Call call({}, three, false, std::make_shared<NoSink>());
    call.run(20 * kSec);
    const auto rates = [&] {
        return std::to_string(call.pictureAdvice->kbps[0]) + ", " + std::to_string(call.pictureAdvice->kbps[1]) + ", " +
               std::to_string(call.pictureAdvice->kbps[2]) + " kbit/s";
    };
    std::printf("        %-46s %s\n", "three sizes on a good path", rates().c_str());
    for (size_t i = 0; i < 3; ++i) PROMISE("simulcast", call.pictureAdvice->kbps[i] > 0 && call.bytesOfRid[rids[i]] > 0, "one is not sent");
    call.ends[0].path.limits.kbps = 350;
    call.run(15 * kSec);
    std::printf("        %-46s %s\n", "on one of 350 kbit/s", rates().c_str());
    PROMISE("simulcast", call.pictureAdvice->kbps[0] > 0 && call.pictureAdvice->kbps[2] == 0, "the wrong ones were left out");
}

void together() {
    PathLimits path;
    path.jitter = 10 * kMs;
    Call call(path);
    call.pictures->slower = 200 * kMs;
    call.run(15 * kSec);
    const auto picture = call.pictures->timing();
    PROMISE("together", picture.has_value() && !call.pictures->shown.empty(), "there are no pictures");
    // After they were captured, both by the one clock there is here.
    const Shown& last = call.pictures->shown.back();
    const double pictures = ms(last.at - last.captured + call.pictures->slower);
    const double sound = ms(call.sounds->least + SoundSink::kWait + call.sounds->extra);
    std::printf("        %-46s pictures after %.0f ms, sound after %.0f\n", "pictures that take 200 ms to decode", pictures, sound);
    PROMISE("together", std::abs(pictures - sound) < 60 && call.pictures->extra == 0, "they are apart");
}

// Somebody has each picture for 10 ms, and now and then keeps one.
void throughATap() {
    Call call(PathLimits{});
    CallMedia& media = *call.ends[0].media;
    call.run(5 * kSec);
    const auto tap = std::make_shared<FrameTap>();
    uint64_t taken = 0, kept = 0, keys = 0;
    std::optional<uint16_t> before;
    tap->attach(FrameTap::Side::Sender, true,
        [&](TappedFrame f) {
            f.frame.through = true;
            media.sendFrame(kPicture, std::move(f.frame), call.now);
        },
        [&](const std::optional<std::string>&) -> std::optional<uint8_t> {
            call.pictureAdvice->keyFrames.fetch_or(1);
            return uint8_t{0};
        });
    tap->setWake([&] {
        call.events.emplace(call.now + 10 * kMs, [&] {
            std::optional<TappedFrame> f = tap->take();
            if (!f) return;   // taken away meanwhile
            PROMISE("taps", taken > 0 || f->frame.key, "the first is no key picture");
            PROMISE("taps", f->number && f->needs && (f->frame.key ? f->needs->empty() : f->needs->size() == 1 && before == (*f->needs)[0]),
                    "a picture does not say which one it needs");
            before = f->number;
            ++taken;
            keys += f->frame.key ? 1 : 0;
            if (taken % 100 == 0) {
                ++kept;
                return;
            }
            PROMISE("taps", tap->write(f->id, std::move(f->frame.bytes)), "a picture was not taken back");
            PROMISE("taps", !tap->write(f->id, {}), "one was taken back twice");
        });
    });
    call.pictureAdvice->setTap(tap);
    const Micros began = call.now;
    call.run(21 * kSec);
    const Call::Numbers n = call.numbers(began + kSec, began + 20 * kSec);
    std::printf("        %-46s %s\n", "through a tap, 1 of 100 kept", n.text().c_str());
    // (For each that is kept the other end waits 300 ms, and asks for a key picture.)
    PROMISE("taps", kept > 3 && n.fps > 24 && n.gap < 700, "too few pictures");
    PROMISE("taps", keys <= kept + 2, std::to_string(keys) + " key pictures for " + std::to_string(kept) + " that were kept");

    const uint64_t had = keys;
    PROMISE("taps", tap->askKey(std::nullopt) == uint8_t{0} && call.runUntil(kSec, [&] { return keys > had; }), "no key picture when asked");

    tap->detach();
    call.pictureAdvice->setTap(nullptr);
    const size_t shown = call.pictures->shown.size();
    call.run(2 * kSec);
    PROMISE("taps", call.pictures->shown.size() > shown + 45, "it does not go on without the tap");
}

void overTransport() {
    PathLimits path;
    path.loss = 0.02;
    Call call(path, {}, true);
    std::map<std::string, int> at;   // who has an address
    std::vector<Candidate> found[2];
    for (int i = 0; i < 2; ++i) {
        End& e = call.ends[i];
        e.address = *NetAddress::parse(i == 0 ? "192.168.1.10:5000" : "192.168.1.11:5001");
        at[e.address.toString()] = i;
        TransportConfig config;
        config.ice.hosts = {e.address};
        config.ice.controlling = i == 0;
        PeerTransport::Callbacks c;
        c.send = [&call, &at, i](const NetAddress& to, ByteView d) {
            const auto when = call.ends[i].path.pass(d.size() + kUdp, call.now, call.random);
            if (!when) return;
            call.events.emplace(*when, [&call, &at, from = call.ends[i].address, to, copy = ByteBuffer(d.begin(), d.end())] {
                if (const auto it = at.find(to.toString()); it != at.end()) call.ends[it->second].transport->receive(from, copy, call.now);
            });
        };
        c.state = [&call, i](TransportState s) {
            call.ends[i].media->setConnected(s == TransportState::Connected || s == TransportState::Disconnected, call.now);
        };
        c.rtp = [&call, i](ByteView p) { call.ends[i].media->receiveRtp(p, call.now); };
        c.rtcp = [&call, i](ByteView p) { call.ends[i].media->receiveRtcp(p, call.now); };
        c.candidate = [&found, i](const Candidate& one) { found[i].push_back(one); };
        e.transport = std::make_unique<PeerTransport>(std::move(config), std::move(c));
    }
    PeerTransport &a = *call.ends[0].transport, &b = *call.ends[1].transport;
    a.ice().gather(call.now);
    b.ice().gather(call.now);
    b.ice().setRemote(a.ice().local(), call.now);
    a.ice().setRemote(b.ice().local(), call.now);
    b.setRemote(DtlsRole::Client, {a.fingerprint()}, call.now);
    a.setRemote(DtlsRole::Server, {b.fingerprint()}, call.now);
    const auto trickle = [&] {
        for (const Candidate& c : std::exchange(found[0], {})) b.ice().addRemote(c, call.now);
        for (const Candidate& c : std::exchange(found[1], {})) a.ice().addRemote(c, call.now);
    };
    const auto more = [&](size_t pictures, Micros within) {
        const size_t had = call.pictures->shown.size();
        return call.runUntil(within, [&] {
            trickle();
            return call.pictures->shown.size() > had + pictures;
        });
    };
    PROMISE("transport", more(300, 30 * kSec), "no pictures came: " + a.error() + " / " + b.error());

    // The one that receives goes to another network, and ICE starts over.
    at.erase(call.ends[1].address.toString());
    call.ends[1].address = *NetAddress::parse("192.168.7.7:6000");
    at[call.ends[1].address.toString()] = 1;
    a.ice().restart(call.now);
    b.ice().restart(call.now);
    b.ice().setRemote(a.ice().local(), call.now);
    a.ice().setRemote(b.ice().local(), call.now);
    for (const Candidate& c : a.ice().localCandidates()) b.ice().addRemote(c, call.now);
    const Micros moved = call.now;
    PROMISE("transport", call.runUntil(20 * kSec, [&] {
        const auto way = a.ice().selected();
        return way && way->remote == call.ends[1].address;
    }), "the new way was not found");
    const Micros foundAfter = call.now - moved;
    PROMISE("transport", more(150, 15 * kSec), "the pictures did not go on");
    std::printf("        %-46s a new way after %.0f ms, %zu pictures in all\n", "another network, ICE restarted", ms(foundAfter),
                call.pictures->shown.size());
}

// The way pages are told to negotiate: whoever needs to offers, the polite one
// gives way.
void glare() {
    int collisions = 0;
    for (uint32_t seed = 0; seed < 40; ++seed) {
        gWhere = "glare, " + std::to_string(seed);
        std::mt19937 random(seed);
        JsepConfig config;
        config.audioCodecs = soundCodecs();
        config.videoCodecs = pictureCodecs();
        config.audioExtensions = config.videoExtensions = {{1, kMidUri, Direction::SendRecv}, {3, kTransportSequenceUri, Direction::SendRecv}};
        config.fingerprints = {{"sha-256", std::vector<uint8_t>(32, 0xAB)}};
        config.random = [&random] { return static_cast<uint32_t>(random()); };
        JsepSession peers[2] = {JsepSession(config), JsepSession(config)};   // the second is polite
        std::deque<DescriptionText> toward[2];

        const auto offer = [&](int i) {
            if (peers[i].state() != SignalingState::Stable || !peers[i].negotiationNeeded()) return;
            const JsepResult r = peers[i].setLocal(std::nullopt, "");
            PROMISE("glare", !r.error, "an offer: " + r.error.message);
            toward[1 - i].push_back(*peers[i].pendingLocal());
        };
        const auto hear = [&](int i) {
            const DescriptionText d = std::move(toward[i].front());
            toward[i].pop_front();
            if (d.type == SdpType::Offer && peers[i].state() != SignalingState::Stable) {
                ++collisions;
                if (i == 0) return;   // the impolite one goes on with its own
            }
            JsepResult r = peers[i].setRemote(d.type, d.sdp);
            PROMISE("glare", !r.error, "a description was refused: " + r.error.message);
            if (d.type != SdpType::Offer) return;
            r = peers[i].setLocal(std::nullopt, "");
            PROMISE("glare", !r.error, "an answer: " + r.error.message);
            toward[1 - i].push_back(*peers[i].currentLocal());
        };
        for (int step = 0; step < 200; ++step) {
            const int i = static_cast<int>(random() % 2);
            const uint32_t what = random() % 10;
            if (what == 0 && step < 120)
                peers[i].addTransceiver(random() % 2 ? MediaKind::Audio : MediaKind::Video, Direction::SendRecv, "t" + std::to_string(step), {"s"});
            else if (what == 1 && step < 120) peers[i].restartIce();
            else if (what < 5) offer(i);
            else if (!toward[i].empty()) hear(i);
        }
        for (int round = 0; round < 50; ++round)
            for (int i = 0; i < 2; ++i) {
                while (!toward[i].empty()) hear(i);
                offer(i);
            }
        for (const JsepSession& p : peers)
            PROMISE("glare", p.state() == SignalingState::Stable && !p.negotiationNeeded(), "they do not come to an end");
        const std::vector<MediaPlan> a = peers[0].media(), b = peers[1].media();
        PROMISE("glare", a.size() == b.size(), "they do not agree on what there is");
        for (size_t i = 0; i < a.size(); ++i)
            PROMISE("glare", a[i].mid == b[i].mid && a[i].kind == b[i].kind && a[i].direction == reversed(b[i].direction), "they differ in a section");
        const std::vector<TransportPlan> ta = peers[0].transports(), tb = peers[1].transports();
        PROMISE("glare", ta.size() == tb.size() && (ta.empty() || (ta[0].local == tb[0].remote && ta[0].remote == tb[0].local)),
                "they differ in their ICE parameters");
    }
    PROMISE("glare", collisions > 20, "there was hardly any");
    std::printf("        %d offers met another, in 40 runs\n", collisions);
}

}  // namespace

int main(int argc, char** argv) {
    const std::vector<std::pair<std::string, void (*)()>> parts = {
        {"survives", survives}, {"adapts", adapts},           {"layers", layers}, {"simulcast", simulcast},
        {"together", together}, {"taps", throughATap}, {"transport", overTransport}, {"glare", glare},
    };
    bool any = false;
    for (const auto& [name, part] : parts) {
        if (argc > 1 && name != argv[1]) continue;
        any = true;
        gWhere = name;
        part();
        std::printf("holds   %s\n", name.c_str());
        std::fflush(stdout);
    }
    if (!any) std::printf("no such part\n");
    return any ? 0 : 2;
}
