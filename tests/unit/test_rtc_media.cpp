// The pieces of a call's network half, each by itself.
//
//   feedback   when packets came, there and back in few bytes
//   repairs    FlexFEC, RED and RTX give the lost packet back as it was
//   pictures   descriptors, and whole pictures in an order that can be decoded
//   units      H.264 and AV1 in packets and out of them, and which needs which
//   shares     who gets how much
//   streams    a TURN server's messages over TCP, and over TLS with its certificate
//
//   bro_rtc_media_test [part]    a part by its name, or all of them

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#endif

#include "net/rtc/media/allocation.h"
#include "net/rtc/media/av_sync.h"
#include "net/rtc/media/fec.h"
#include "net/rtc/media/frame_buffer.h"
#include "net/rtc/media/rtx.h"
#include "net/rtc/media/twcc.h"
#include "net/rtc/media/video_units.h"
#include "net/rtc/transport/turn_stream.h"

#include <openssl/bio.h>
#include <openssl/ec.h>
#include <openssl/evp.h>
#include <openssl/pem.h>
#include <openssl/ssl.h>
#include <openssl/x509.h>
#include <openssl/x509v3.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <random>
#include <string>
#include <utility>
#include <vector>

using namespace bro::net;
using namespace bro::net::rtc;

namespace {

std::string gWhere;

[[noreturn]] void broken(int line, const char* what) {
    std::printf("BROKEN  %s, line %d: %s\n", gWhere.c_str(), line, what);
    std::fflush(stdout);
    std::_Exit(1);
}
#define CHECK(cond) do { if (!(cond)) broken(__LINE__, #cond); } while (0)

ByteBuffer some(std::mt19937& random, size_t size) {
    ByteBuffer b(size);
    for (uint8_t& x : b) x = static_cast<uint8_t>(random());
    return b;
}

// --- Feedback ---

void feedback() {
    std::mt19937 random(3);
    for (int round = 0; round < 50; ++round) {
        TwccFeedback f;
        f.sender = 1;
        f.media = 2;
        f.base = static_cast<uint16_t>(65500 + round);
        f.number = static_cast<uint8_t>(round);
        Micros at = 500'000'000 + static_cast<Micros>(random() % 1'000'000);
        const uint32_t often = random() % 4;   // how much of it is missing
        for (int i = 0; i < 1 + round * 6; ++i) {
            at += static_cast<Micros>(random() % (random() % 20 == 0 ? 200'000 : 3'000));
            if (i != 0 && random() % 4 < often) f.arrivals.push_back(std::nullopt);
            else f.arrivals.push_back(at - (random() % 10 == 0 ? 2'000 : 0));   // now and then one was overtaken
        }
        while (!f.arrivals.empty() && !f.arrivals.back()) f.arrivals.pop_back();
        const std::vector<TwccFeedback> back = TwccFeedback::parse(f.write());
        CHECK(back.size() == 1 && back[0].base == f.base && back[0].number == f.number);
        CHECK(back[0].arrivals.size() == f.arrivals.size());
        const Micros shift = *back[0].arrivals[0] - *f.arrivals[0];
        for (size_t i = 0; i < f.arrivals.size(); ++i) {
            CHECK(back[0].arrivals[i].has_value() == f.arrivals[i].has_value());
            if (f.arrivals[i]) CHECK(std::abs(*back[0].arrivals[i] - *f.arrivals[i] - shift) <= 500);
        }
    }
    // What is sent, lost and heard of.
    TwccSender out;
    TwccReceiver in;
    Micros now = 1'000'000;
    size_t lost = 0, told = 0, came = 0;
    for (int i = 0; i < 3000; ++i, now += 2'000) {
        const uint16_t number = out.sent(1000, 0, now);
        if (i % 10 == 3) ++lost;
        else in.received(number, now + 30'000);
        for (const TwccFeedback& f : in.feedback(1, 2, now + 30'000))
            for (const PacketResult& r : out.heard(f, now + 60'000)) {
                ++told;
                came += r.arrivedAt ? 1 : 0;
            }
    }
    CHECK(told > 2900 && told - came > lost - 10 && told - came <= lost);
    CHECK(out.rtt() >= 25'000 && out.rtt() <= 120'000);
}

// --- Repairs ---

RtpPacket packetOf(uint16_t sequence, const ByteBuffer& payload) {
    RtpPacket p;
    p.marker = sequence % 5 == 0;
    p.payloadType = 96;
    p.sequence = sequence;
    p.timestamp = 90'000u + sequence / 5u * 3000u;
    p.ssrc = 77;
    p.payload = payload;
    return p;
}

void repairs() {
    std::mt19937 random(5);
    for (int round = 0; round < 40; ++round) {
        // Three repairs for ten packets make up for any three in a row.
        std::vector<ByteBuffer> packets;
        FecMaker maker;
        for (int i = 0; i < 10; ++i) {
            const ByteBuffer payload = some(random, 1 + random() % 1100);
            packets.push_back(packetOf(static_cast<uint16_t>(65530 + i), payload).write());
            maker.add(packets.back());
        }
        const std::vector<ByteBuffer> made = maker.pictureEnds({0.3, 1});
        CHECK(made.size() == 3);
        const size_t gone = random() % 8;
        FecUser user(77);
        for (size_t i = 0; i < packets.size(); ++i)
            if (i < gone || i >= gone + 3) user.packet(packets[i], static_cast<uint16_t>(65530 + i));
        std::vector<ByteBuffer> back;
        for (const ByteBuffer& r : made) {
            user.repair(r);
            for (ByteBuffer& p : user.recovered()) back.push_back(std::move(p));
        }
        CHECK(back.size() == 3);
        for (size_t i = 0; i < 3; ++i) CHECK(std::find(back.begin(), back.end(), packets[gone + i]) != back.end());
    }
    CHECK(planFec(0, 1, 200'000).share == 0 && planFec(0.05, 1, 20'000).share == 0);
    CHECK(planFec(0.05, 1, 200'000).share > 0.08 && planFec(0.9, 9, 400'000).share <= 0.5);
    // One far from the first needs the longer masks.
    for (const int place : {14, 15, 45, 46, 63}) {
        const ByteBuffer payload = some(random, 100), other = some(random, 60);
        const ByteBuffer first = packetOf(100, payload).write(), last = packetOf(static_cast<uint16_t>(100 + place), other).write();
        FecUser user(77);
        user.packet(first, 100);
        user.repair(makeRepair({&first, &last}, 77, 100, 1 | uint64_t{1} << place));
        const std::vector<ByteBuffer> back = user.recovered();
        CHECK(back.size() == 1 && back[0] == last);
    }

    const ByteBuffer one = some(random, 70), two = some(random, 90), three = some(random, 80);
    const ByteBuffer red = writeRed({{111, 1920, one}, {111, 960, two}, {111, 0, three}});
    const auto blocks = readRed(red);
    CHECK(blocks && blocks->size() == 3 && (*blocks)[0].before == 1920 && (*blocks)[1].before == 960);
    CHECK(std::equal(one.begin(), one.end(), (*blocks)[0].data.begin(), (*blocks)[0].data.end()));
    CHECK(std::equal(three.begin(), three.end(), (*blocks)[2].data.begin(), (*blocks)[2].data.end()));
    for (size_t size = 0; size < 12; ++size) (void)readRed(ByteView(red).first(size));

    const ByteBuffer payload = some(random, 500);
    const ByteBuffer original = packetOf(4711, payload).write();
    SentPackets sent;
    sent.keep(original, 1'000'000);
    CHECK(!sent.again(77, 4711, 30'000, 1'010'000) && !sent.again(77, 4710, 0, 1'100'000));
    const ByteBuffer* const again = sent.again(77, 4711, 30'000, 1'100'000);
    CHECK(again && *again == original);
    const ByteBuffer body = repeatPayload(*again);
    RtpPacket repeat = packetOf(9, body);
    repeat.timestamp = wire::get32(original.data() + 4);
    repeat.marker = (original[1] & 0x80) != 0;
    repeat.payloadType = 97;
    repeat.ssrc = 78;
    const auto back = unrepeat(repeat, 77, 96, 5, 4);
    CHECK(back && *back == original);
}

// --- Pictures ---

void descriptors() {
    std::mt19937 random(9);
    for (const VideoPayload kind : {VideoPayload::Vp8, VideoPayload::Vp9})
        for (int temporal = 1; temporal <= 3; ++temporal)
            for (const bool key : {true, false}) {
                FrameLayers l;
                l.temporalCount = static_cast<uint8_t>(temporal);
                l.temporal = static_cast<uint8_t>(key ? 0 : temporal - 1);
                l.widths = {320, 640};
                l.heights = {180, 360};
                if (kind == VideoPayload::Vp9) l.spatialCount = 2;
                ByteBuffer frame = some(random, 5000);
                frame[0] = static_cast<uint8_t>(key ? frame[0] & 0xFE : frame[0] | 1);
                const std::vector<ByteBuffer> pieces = packetizeFrame(kind, frame, key, l, {0x7FFE, 200}, 1100);
                ByteBuffer whole;
                for (size_t i = 0; i < pieces.size(); ++i) {
                    CHECK(pieces[i].size() <= 1100);
                    const auto d = VideoDescriptor::read(kind, pieces[i]);
                    CHECK(d && d->start == (i == 0) && d->picture == 0x7FFE);
                    if (i == 0) CHECK(d->key == key);
                    if (l.temporalCount > 1 || l.spatialCount > 1) CHECK(d->temporal == l.temporal && d->base == 200);
                    wire::addBytes(whole, ByteView(pieces[i]).subspan(d->size));
                }
                CHECK(whole == frame);
            }
}

struct Feed {
    FrameBuffer buffer{VideoPayload::Vp8};
    uint16_t sequence = 10, picture = 0;
    uint8_t base = 0;

    void put(uint32_t number, uint8_t temporal, bool sync, bool key, bool lost) {
        FrameLayers l;
        l.temporalCount = 3;
        l.temporal = temporal;
        l.sync = sync;
        ByteBuffer frame(3000, static_cast<uint8_t>(number));
        frame[0] = key ? 0 : 1;
        ++picture;
        if (temporal == 0) ++base;
        const std::vector<ByteBuffer> pieces = packetizeFrame(VideoPayload::Vp8, frame, key, l, {picture, base}, 1100);
        for (size_t i = 0; i < pieces.size(); ++i) {
            RtpPacket p;
            p.sequence = sequence++;
            p.timestamp = number * 3000;
            p.marker = i + 1 == pieces.size();
            p.payload = pieces[i];
            if (!(lost && i == 1)) buffer.insert(p, at(number));
        }
    }
    static Micros at(uint32_t number) { return 1'000'000 + number * 100'000 / 3; }
};

void pictures() {
    descriptors();
    static constexpr uint8_t kLayer[] = {0, 2, 1, 2};
    // One of the topmost layer is missing: the layers below go on.
    // One of the lowest: nothing after it, until there is a key picture.
    for (const uint32_t missing : {13u, 12u}) {
        Feed f;
        std::vector<uint32_t> shown;
        Micros asked = 0;
        for (uint32_t n = 0; n < 60; ++n) {
            const bool key = n == 0 || (asked && n % 4 == 0 && n > 40);
            f.put(n, key ? uint8_t{0} : kLayer[n % 4], n % 4 == 1 || n % 4 == 2, key, n == missing);
            for (Micros t = Feed::at(n); t < Feed::at(n + 1); t += 1'000) {
                while (const auto whole = f.buffer.next(t)) shown.push_back(whole->timestamp / 3000);
                if (f.buffer.wantsKeyFrame(t) && n > 0 && !asked) asked = t;
            }
        }
        CHECK(std::is_sorted(shown.begin(), shown.end()));
        CHECK(std::find(shown.begin(), shown.end(), missing) == shown.end());
        const auto between = [&](uint32_t from, uint32_t to) {
            return std::count_if(shown.begin(), shown.end(), [&](uint32_t n) { return n >= from && n < to; });
        };
        if (missing == 13) {
            // (But for the next of its layer, which may need it: 15.)
            CHECK(!asked && between(0, 13) == 13 && between(14, 15) == 1 && between(16, 55) == 39);
        } else {
            CHECK(asked && asked < Feed::at(12) + 700'000);
            CHECK(between(0, 12) == 12 && between(13, 41) == 0 && between(44, 55) > 8);
        }
    }
}

// --- Pictures of units: H.264 and AV1 ---

struct BitWriter {
    ByteBuffer bytes;
    size_t count = 0;
    BitWriter& put(uint32_t value, int bits) {
        for (int i = bits - 1; i >= 0; --i, ++count) {
            if (count % 8 == 0) bytes.push_back(0);
            bytes.back() = static_cast<uint8_t>(bytes.back() | (value >> i & 1) << (7 - count % 8));
        }
        return *this;
    }
};

/// A unit with a start code before it, and nothing in it that looks like one.
void addUnit(ByteBuffer& to, std::mt19937& random, uint8_t header, size_t size) {
    wire::add32(to, 1);
    wire::add8(to, header);
    for (size_t i = 0; i < size; ++i) wire::add8(to, (random() & 0xFFu) | (i == 0 ? 0x81u : 1u));
}

ByteBuffer h264Picture(std::mt19937& random, bool key) {
    ByteBuffer frame;
    if (key) {
        addUnit(frame, random, 0x67, 12);
        addUnit(frame, random, 0x68, 4);
    }
    addUnit(frame, random, key ? 0x65 : 0x41, 2500);
    return frame;
}

struct Seen {
    std::vector<uint32_t> shown;
    Micros asked = 0;
    void until(FrameBuffer& buffer, uint32_t n) {
        for (Micros t = Feed::at(n); t < Feed::at(n + 1); t += 1'000) {
            while (const auto whole = buffer.next(t)) shown.push_back(whole->timestamp / 3000);
            if (buffer.wantsKeyFrame(t) && n > 0 && !asked) asked = t;
        }
    }
    std::ptrdiff_t between(uint32_t from, uint32_t to) const {
        return std::count_if(shown.begin(), shown.end(), [&](uint32_t n) { return n >= from && n < to; });
    }
};

void h264() {
    std::mt19937 random(31);
    for (const bool key : {true, false}) {
        const ByteBuffer frame = h264Picture(random, key);
        const std::vector<ByteBuffer> pieces = packetizeFrame(VideoPayload::H264, frame, key, {}, {}, 1100);
        CHECK(pieces.size() == (key ? 4u : 3u));   // the parameter sets together, and a slice in three
        for (size_t i = 0; i < pieces.size(); ++i) {
            CHECK(pieces[i].size() <= 1100);
            const auto d = VideoDescriptor::read(VideoPayload::H264, pieces[i]);
            CHECK(d && d->start == (key && i == 0) && (i != 0 || key || d->perhaps));
            if (i > 0) CHECK(d->key == key);
        }
        CHECK(joinFrame(VideoPayload::H264, std::vector<ByteView>(pieces.begin(), pieces.end())) == frame);
    }
    // Two packets of each picture change places. Of one the last is missing:
    // nothing after it, until there is a key picture.
    FrameBuffer buffer{VideoPayload::H264};
    Seen seen;
    uint16_t sequence = 65500;
    for (uint32_t n = 0; n < 60; ++n) {
        const std::vector<ByteBuffer> pieces =
            packetizeFrame(VideoPayload::H264, h264Picture(random, n == 0 || n == 35), n == 0 || n == 35, {}, {}, 1100);
        std::vector<RtpPacket> packets;
        for (size_t i = 0; i < pieces.size(); ++i) {
            RtpPacket p;
            p.sequence = sequence++;
            p.timestamp = n * 3000;
            p.marker = i + 1 == pieces.size();
            p.payload = pieces[i];
            packets.push_back(p);
        }
        if (n == 20) packets.pop_back();
        std::swap(packets[0], packets[1]);
        for (const RtpPacket& p : packets) buffer.insert(p, Feed::at(n));
        seen.until(buffer, n);
    }
    CHECK(std::is_sorted(seen.shown.begin(), seen.shown.end()));
    CHECK(seen.between(0, 20) == 20 && seen.between(20, 35) == 0 && seen.between(35, 55) == 20);
    CHECK(seen.asked > Feed::at(20) && seen.asked < Feed::at(35));
}

void av1() {
    std::mt19937 random(33);
    {
        // A sequence of 1280x720, and a frame that goes on in a second packet.
        BitWriter s;
        s.put(0, 3).put(0, 1).put(0, 1).put(0, 1).put(0, 1).put(0, 5).put(0, 12).put(5, 5);
        s.put(10, 4).put(9, 4).put(1279, 11).put(719, 10).put(0, 6);
        const ByteBuffer body = some(random, 300);
        ByteBuffer one, two;
        wire::add8(one, 0x68);   // goes on, two units, a new sequence
        wire::add8(one, static_cast<uint32_t>(s.bytes.size() + 1));
        wire::add8(one, 0x08);
        wire::addBytes(one, s.bytes);
        wire::add8(one, 0x30);
        wire::addBytes(one, ByteView(body).first(200));
        wire::add8(two, 0x90);   // the rest of one
        wire::addBytes(two, ByteView(body).subspan(200));
        const auto first = VideoDescriptor::read(VideoPayload::Av1, one), second = VideoDescriptor::read(VideoPayload::Av1, two);
        CHECK(first && first->start && first->key && second && !second->start && !second->perhaps);
        ByteBuffer wanted;
        wire::add16(wanted, 0x1200);
        wire::add8(wanted, 0x0A);
        wire::add8(wanted, static_cast<uint32_t>(s.bytes.size()));
        wire::addBytes(wanted, s.bytes);
        wire::add8(wanted, 0x32);
        wire::add16(wanted, 0xAC02);   // 300
        wire::addBytes(wanted, body);
        const ByteBuffer whole = joinFrame(VideoPayload::Av1, {ByteView(one), ByteView(two)});
        CHECK(whole == wanted);
        CHECK((av1Size(whole) == std::pair<int, int>(1280, 720)));
        for (size_t size = 0; size < one.size(); ++size) (void)joinFrame(VideoPayload::Av1, {ByteView(one).first(size)});
        for (size_t size = 0; size < whole.size(); ++size) (void)av1Size(ByteView(whole).first(size));
    }
    // Two rates: each second picture is needed by none. Which needs which is
    // only in the dependency descriptor.
    for (const uint32_t missing : {13u, 12u}) {
        FrameBuffer buffer{VideoPayload::Av1};
        Seen seen;
        for (uint32_t n = 0; n < 50; ++n) {
            const bool key = n == 0 || n == 40;
            BitWriter d;
            d.put(3, 2).put(key ? 0 : n % 2 == 0 ? 1 : 2, 6).put((n + 65520) & 0xFFFF, 16);
            if (key) {
                d.put(0x10, 5).put(0, 6).put(1, 5);
                d.put(0, 2).put(1, 2).put(3, 2);           // whole; of the lower rate; of the higher
                d.put(0, 12);
                d.put(0, 1).put(1, 1).put(1, 4).put(0, 1).put(1, 1).put(0, 4).put(0, 1);   // needs none, 2 before, 1 before
                d.put(0, 1).put(0, 1);
            }
            ByteBuffer payload;
            wire::add8(payload, key ? 0x18 : 0x10);
            wire::add8(payload, 0x30);
            wire::addBytes(payload, some(random, 50));
            RtpPacket p;
            p.sequence = static_cast<uint16_t>(65530 + n);
            p.timestamp = n * 3000;
            p.marker = true;
            p.payload = payload;
            p.dependencies = d.bytes;
            if (n != missing) buffer.insert(p, Feed::at(n));
            seen.until(buffer, n);
        }
        CHECK(std::is_sorted(seen.shown.begin(), seen.shown.end()));
        if (missing == 13) CHECK(!seen.asked && seen.between(0, 13) == 13 && seen.between(13, 14) == 0 && seen.between(14, 45) == 31);
        else CHECK(seen.asked && seen.between(0, 12) == 12 && seen.between(12, 40) == 0 && seen.between(40, 45) == 5);
    }
}

void units() {
    h264();
    av1();
}

// --- Shares ---

void shares() {
    const auto one = [](double priority) {
        SenderNeed s;
        EncodingNeed e;
        e.priority = priority;
        s.encodings = {e};
        s.had = {100};
        return s;
    };
    const auto split = shareOut(1000, {one(1), one(3)});
    CHECK(split[0][0] + split[1][0] <= 1000.5 && split[0][0] + split[1][0] > 990);
    CHECK(split[1][0] > 2.5 * split[0][0]);
    const auto plenty = shareOut(100'000, {one(1), one(3)});
    CHECK(plenty[0][0] == 2500 && plenty[1][0] == 2500);

    SenderNeed three;
    for (size_t i = 0; i < 3; ++i) three.encodings.push_back(needOf({}, 0, 0, i, 3));
    three.had = {0, 0, 0};
    const auto on = [&](double kbps) {
        const auto s = shareOut(kbps, {three});
        three.had = s[0];
        return std::count_if(s[0].begin(), s[0].end(), [](double k) { return k > 0; });
    };
    CHECK(on(100) == 1 && on(5000) == 3 && on(60) == 1);
    // Near the edge it stays as it is, on or off.
    std::ptrdiff_t changes = 0, had = on(260);
    for (int i = 0; i < 200; ++i) {
        const std::ptrdiff_t now = on(260 + 11 * std::sin(static_cast<double>(i)));
        changes += now != had ? 1 : 0;
        had = now;
    }
    CHECK(changes <= 1);

    AvSync sync;
    const std::vector<AvSync::Stream> streams = {{1, "a", 50'000}, {2, "a", 250'000}, {3, "b", 10'000}, {4, "a", 3'000'000}};
    for (int i = 0; i < 40; ++i) sync.settle(streams);
    CHECK(std::abs(sync.extra(1) - 200'000) <= 20'000 && sync.extra(2) == 0 && sync.extra(3) == 0);
}

// --- Streams ---

struct Identity {
    EVP_PKEY* key = nullptr;
    X509* x509 = nullptr;
    std::string pem;

    explicit Identity(const char* name) {
        key = EVP_EC_gen("P-256");
        x509 = X509_new();
        CHECK(key && x509);
        X509_set_version(x509, 2);
        ASN1_INTEGER_set(X509_get_serialNumber(x509), 1);
        X509_gmtime_adj(X509_getm_notBefore(x509), -3600);
        X509_gmtime_adj(X509_getm_notAfter(x509), 3600);
        X509_set_pubkey(x509, key);
        X509_NAME* const subject = X509_NAME_new();
        X509_NAME_add_entry_by_txt(subject, "CN", MBSTRING_ASC, reinterpret_cast<const unsigned char*>(name), -1, -1, 0);
        X509_set_subject_name(x509, subject);
        X509_set_issuer_name(x509, subject);
        X509_NAME_free(subject);
        GENERAL_NAMES* const names = sk_GENERAL_NAME_new_null();
        GENERAL_NAME* const one = GENERAL_NAME_new();
        ASN1_IA5STRING* const text = ASN1_IA5STRING_new();
        ASN1_STRING_set(text, name, -1);
        GENERAL_NAME_set0_value(one, GEN_DNS, text);
        sk_GENERAL_NAME_push(names, one);
        X509_add1_ext_i2d(x509, NID_subject_alt_name, names, 0, 0);
        GENERAL_NAMES_free(names);
        CHECK(X509_sign(x509, key, EVP_sha256()) > 0);
        BIO* const bio = BIO_new(BIO_s_mem());
        PEM_write_bio_X509(bio, x509);
        char buffer[4096];
        for (int n; (n = BIO_read(bio, buffer, sizeof buffer)) > 0;) pem.append(buffer, static_cast<size_t>(n));
        BIO_free(bio);
    }
    ~Identity() {
        X509_free(x509);
        EVP_PKEY_free(key);
    }
    Identity(const Identity&) = delete;
};

/// Says back what it hears.
struct TlsEcho {
    SSL_CTX* ctx = SSL_CTX_new(TLS_server_method());
    SSL* ssl = nullptr;
    BIO *in = BIO_new(BIO_s_mem()), *out = BIO_new(BIO_s_mem());
    size_t heard = 0;

    explicit TlsEcho(const Identity& who) {
        CHECK(SSL_CTX_use_certificate(ctx, who.x509) == 1 && SSL_CTX_use_PrivateKey(ctx, who.key) == 1);
        ssl = SSL_new(ctx);
        BIO_set_mem_eof_return(in, -1);
        SSL_set_bio(ssl, in, out);
        SSL_set_accept_state(ssl);
    }
    ~TlsEcho() {
        SSL_free(ssl);
        SSL_CTX_free(ctx);
    }
    TlsEcho(const TlsEcho&) = delete;

    ByteBuffer receive(ByteView bytes) {
        if (!bytes.empty()) BIO_write(in, bytes.data(), static_cast<int>(bytes.size()));
        uint8_t buffer[4096];
        for (int n; (n = SSL_read(ssl, buffer, sizeof buffer)) > 0;) {
            heard += static_cast<size_t>(n);
            SSL_write(ssl, buffer, n);
        }
        ByteBuffer back;
        for (int n; (n = BIO_read(out, buffer, sizeof buffer)) > 0;) wire::addBytes(back, ByteView(buffer, static_cast<size_t>(n)));
        return back;
    }
};

std::vector<ByteBuffer> turnMessages(std::mt19937& random) {
    std::vector<ByteBuffer> all;
    for (int i = 0; i < 60; ++i) {
        ByteBuffer m;
        if (i % 3 == 0) {   // a STUN message, whose length is a multiple of 4
            const size_t size = random() % 100 * 4;
            wire::add16(m, 0x0016);
            wire::add16(m, static_cast<uint32_t>(size));
            wire::add32(m, 0x2112A442);
            wire::addBytes(m, some(random, 12 + size));
        } else {
            const size_t size = 1 + random() % 1200;
            wire::add16(m, 0x4001);
            wire::add16(m, static_cast<uint32_t>(size));
            wire::addBytes(m, some(random, size));
        }
        all.push_back(std::move(m));
    }
    return all;
}

/// `bytes` in pieces of any size, as TCP gives them.
template <typename Take>
void inPieces(std::mt19937& random, ByteView bytes, const Take& take) {
    while (!bytes.empty()) {
        const size_t n = std::min<size_t>(1 + random() % 700, bytes.size());
        take(bytes.first(n));
        bytes = bytes.subspan(n);
    }
}

void streams() {
    std::mt19937 random(21);
    const std::vector<ByteBuffer> messages = turnMessages(random);
    {
        TurnStream one, other;
        for (const ByteBuffer& m : messages) one.send(m);
        inPieces(random, one.outgoing(), [&](ByteView p) { other.receive(p); });
        CHECK(!other.broken() && other.messages() == messages);
        TurnStream wrong;
        wrong.receive(ByteBuffer(8, 0xFF));
        CHECK(wrong.broken());
    }
    const Identity server("turn.test"), stranger("turn.test");
    const auto talk = [&](TurnStream& client, TlsEcho& echo) {
        std::vector<ByteBuffer> back;
        for (int round = 0; round < 200 && !client.broken(); ++round) {
            const ByteBuffer out = std::exchange(client.outgoing(), {});
            ByteBuffer in;
            inPieces(random, out, [&](ByteView p) { wire::addBytes(in, echo.receive(p)); });
            inPieces(random, in, [&](ByteView p) { client.receive(p); });
            for (ByteBuffer& m : client.messages()) back.push_back(std::move(m));
            if (out.empty() && in.empty()) break;
        }
        return back;
    };
    {
        TurnStream client(TurnTls{"turn.test", server.pem});
        TlsEcho echo(server);
        client.send(messages[0]);   // before there is a connection
        CHECK(talk(client, echo) == std::vector<ByteBuffer>{messages[0]} && client.ready());
        for (const ByteBuffer& m : messages) client.send(m);
        CHECK(talk(client, echo) == messages);
    }
    for (const auto& [host, roots] : {std::pair{"turn.test", stranger.pem}, std::pair{"other.test", server.pem}}) {
        TurnStream client(TurnTls{host, roots});
        TlsEcho echo(server);
        client.send(messages[0]);
        CHECK(talk(client, echo).empty() && client.broken() && !client.ready() && echo.heard == 0);
    }
}

}  // namespace

int main(int argc, char** argv) {
    const std::vector<std::pair<std::string, void (*)()>> parts = {
        {"feedback", feedback}, {"repairs", repairs}, {"pictures", pictures},
        {"units", units}, {"shares", shares}, {"streams", streams}};
    bool any = false;
    for (const auto& [name, part] : parts) {
        if (argc > 1 && name != argv[1]) continue;
        any = true;
        gWhere = name;
        part();
        std::printf("holds   %s\n", name.c_str());
    }
    if (!any) std::printf("no such part\n");
    return any ? 0 : 2;
}
