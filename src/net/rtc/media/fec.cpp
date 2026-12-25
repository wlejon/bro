#include "net/rtc/media/fec.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <utility>

namespace bro::net::rtc {

using namespace wire;

namespace {

constexpr size_t kRtpHeader = 12;
constexpr size_t kFixed = 18;                // of a repair, up to the mask
constexpr size_t kMostKept = 256;            // packets of a source
constexpr size_t kMostWaiting = 64;          // repairs that cannot be used yet
constexpr int64_t kNewStream = 4096;

void mix(ByteBuffer& into, size_t at, ByteView with) {
    if (into.size() < at + with.size()) into.resize(at + with.size(), 0);
    for (size_t i = 0; i < with.size(); ++i) into[at + i] ^= with[i];
}

}  // namespace

FecPlan planFec(double lost, double burst, Micros rtt) {
    FecPlan plan;
    if (lost < 0.01) return plan;
    // Under 60 ms a lost packet is there again before its picture is due.
    const double need = std::clamp((static_cast<double>(rtt) - 60'000) / 90'000, 0.0, 1.0);
    const double wanted = std::min(0.5, lost * 2.2 + 0.03 + 0.02 * std::max(0.0, burst - 1));
    plan.share = wanted * need;
    if (plan.share < 0.02) plan.share = 0;
    plan.pictures = rtt > 250'000 ? 2 : 3;
    return plan;
}

// --- Making ---

ByteBuffer withoutNumber(ByteView packet, uint8_t id) {
    ByteBuffer out(packet.begin(), packet.end());
    if (id == 0) return out;
    const auto p = RtpPacket::parse(out);
    if (!p) return out;
    const auto number = p->extension(id);
    if (!number) return out;
    const auto at = static_cast<size_t>(number->data() - out.data());
    std::fill_n(out.begin() + static_cast<std::ptrdiff_t>(at), number->size(), uint8_t{0});
    return out;
}

void FecMaker::add(ByteBuffer packet) {
    if (packet.size() < kRtpHeader) return;
    const uint16_t sequence = get16(packet.data() + 2);
    if (!packets_.empty()) {
        // (A mask reaches so far, and no farther.)
        const auto apart = static_cast<uint16_t>(sequence - get16(packets_.front().data() + 2));
        if (packets_.size() >= kMostTogether || apart >= 64) make();
    }
    packets_.push_back(std::move(packet));
}

std::vector<ByteBuffer> FecMaker::pictureEnds(const FecPlan& plan) {
    plan_ = plan;
    if (!packets_.empty() && (++pictures_ >= plan.pictures || packets_.size() >= 10 || plan.share <= 0)) make();
    return std::exchange(ready_, {});
}

void FecMaker::make() {
    std::vector<ByteBuffer> from = std::exchange(packets_, {});
    pictures_ = 0;
    if (from.empty() || plan_.share <= 0) return;
    const size_t many = from.size();
    const size_t repairs = std::clamp<size_t>(static_cast<size_t>(std::lround(static_cast<double>(many) * plan_.share)), 1, many);
    const uint16_t base = get16(from.front().data() + 2);
    const uint32_t ssrc = get32(from.front().data() + 8);
    // Each takes packets that are far apart, so that a burst costs it only one.
    for (size_t r = 0; r < repairs; ++r) {
        std::vector<const ByteBuffer*> of;
        uint64_t mask = 0;
        for (size_t i = r; i < many; i += repairs) {
            of.push_back(&from[i]);
            mask |= uint64_t{1} << static_cast<uint16_t>(get16(from[i].data() + 2) - base);
        }
        ready_.push_back(makeRepair(of, ssrc, base, mask));
    }
}

ByteBuffer makeRepair(const std::vector<const ByteBuffer*>& packets, uint32_t ssrc, uint16_t base, uint64_t mask) {
    ByteBuffer out(8, 0);
    ByteBuffer body;
    uint32_t length = 0;
    for (const ByteBuffer* p : packets) {
        mix(out, 0, ByteView(*p).first(2));
        length ^= static_cast<uint32_t>(p->size() - kRtpHeader);
        mix(out, 4, ByteView(*p).subspan(4, 4));
        mix(body, 0, ByteView(*p).subspan(kRtpHeader));
    }
    out[0] &= 0x3F;  // the two flags are 0: a mask follows
    put16(out.data() + 2, length);
    add8(out, 1);    // one source
    add24(out, 0);
    add32(out, ssrc);
    add16(out, base);
    // Places from the left; a bit before each part says whether it is the last.
    const auto part = [&](int from, int count) {
        uint64_t bits = 0;
        for (int i = 0; i < count; ++i)
            if (from + i < 64 && (mask >> (from + i) & 1)) bits |= uint64_t{1} << (count - 1 - i);
        return bits;
    };
    const uint64_t beyond15 = mask >> 15, beyond46 = mask >> 46;
    add16(out, static_cast<uint32_t>(part(0, 15)) | (beyond15 ? 0u : 0x8000u));
    if (beyond15) {
        add32(out, static_cast<uint32_t>(part(15, 31)) | (beyond46 ? 0u : 0x80000000u));
        if (beyond46) add64(out, part(46, 63) | uint64_t{1} << 63);
    }
    addBytes(out, body);
    return out;
}

// --- Using ---

void FecUser::packet(ByteView packet, uint16_t sequence16) {
    if (packet.size() < kRtpHeader) return;
    const int64_t sequence = sequences_.take(sequence16);
    if (!packets_.empty() && std::abs(sequence - packets_.rbegin()->first) > kNewStream) {
        packets_.clear();
        waiting_.clear();
    }
    packets_.try_emplace(sequence, packet.begin(), packet.end());
    if (packets_.size() > kMostKept) packets_.erase(packets_.begin());
}

void FecUser::repair(ByteView p) {
    if (p.size() < kFixed + 2 || (p[0] & 0xC0) != 0 || p[8] != 1 || get32(p.data() + 12) != ssrc_) return;
    ++repairs_;
    Repair r;
    const int64_t base = sequences_.peek(get16(p.data() + 16));
    const auto read = [&](uint64_t bits, int count, int from) {
        for (int i = 0; i < count; ++i)
            if (bits >> (count - 1 - i) & 1) r.of.push_back(base + from + i);
    };
    const uint16_t first = get16(p.data() + kFixed);
    size_t at = kFixed + 2;
    read(first & 0x7FFF, 15, 0);
    if (!(first & 0x8000)) {
        if (p.size() < at + 4) return;
        const uint32_t second = get32(p.data() + at);
        at += 4;
        read(second & 0x7FFFFFFF, 31, 15);
        if (!(second & 0x80000000u)) {
            if (p.size() < at + 8) return;
            read(get64(p.data() + at) & ~(uint64_t{1} << 63), 63, 46);
            at += 8;
        }
    }
    if (r.of.empty()) return;
    r.payload.assign(p.begin(), p.end());
    r.body = at;
    r.last = r.of.back();
    waiting_.push_back(std::move(r));
    if (waiting_.size() > kMostWaiting) {
        waiting_.pop_front();
        ++unused_;
    }
}

std::vector<ByteBuffer> FecUser::recovered() {
    std::vector<ByteBuffer> out;
    const int64_t oldest = packets_.empty() ? 0 : packets_.begin()->first;
    for (bool again = true; again;) {
        again = false;
        for (auto it = waiting_.begin(); it != waiting_.end();) {
            const Repair& r = *it;
            int64_t missing = -1;
            size_t many = 0;
            for (const int64_t s : r.of)
                if (!packets_.contains(s)) {
                    missing = s;
                    ++many;
                }
            const bool stale = r.of.front() < oldest && packets_.size() >= kMostKept;
            if (many > 1 && !stale) {
                ++it;
                continue;
            }
            if (many == 1) {
                // What is left when all the others are taken out.
                ByteBuffer packet(kRtpHeader, 0);
                ByteBuffer body(r.payload.begin() + static_cast<std::ptrdiff_t>(r.body), r.payload.end());
                packet[0] = r.payload[0];
                packet[1] = r.payload[1];
                uint32_t length = get16(r.payload.data() + 2);
                std::copy_n(r.payload.begin() + 4, 4, packet.begin() + 4);
                for (const int64_t s : r.of) {
                    if (s == missing) continue;
                    const ByteBuffer& have = packets_.at(s);
                    mix(packet, 0, ByteView(have).first(2));
                    mix(packet, 4, ByteView(have).subspan(4, 4));
                    length ^= static_cast<uint32_t>(have.size() - kRtpHeader);
                    mix(body, 0, ByteView(have).subspan(kRtpHeader));
                }
                packet[0] = static_cast<uint8_t>((packet[0] & 0x3F) | 0x80);
                put16(packet.data() + 2, static_cast<uint32_t>(missing & 0xFFFF));
                put32(packet.data() + 8, ssrc_);
                if (length <= body.size()) {
                    packet.insert(packet.end(), body.begin(), body.begin() + static_cast<std::ptrdiff_t>(length));
                    if (rtpHeaderSize(packet) != 0) {
                        packets_.emplace(missing, packet);
                        out.push_back(std::move(packet));
                        again = true;
                    }
                }
            } else {
                ++unused_;
            }
            it = waiting_.erase(it);
        }
    }
    return out;
}

// --- Sound ---

ByteBuffer writeRed(const std::vector<RedBlock>& blocks) {
    ByteBuffer out;
    if (blocks.empty()) return out;
    std::vector<const RedBlock*> kept;
    for (size_t i = 0; i + 1 < blocks.size(); ++i)
        if (blocks[i].before < 1u << 14 && blocks[i].data.size() < 1u << 10 && !blocks[i].data.empty()) kept.push_back(&blocks[i]);
    for (const RedBlock* b : kept) {
        add8(out, 0x80u | b->payloadType);
        add24(out, b->before << 10 | static_cast<uint32_t>(b->data.size()));
    }
    add8(out, blocks.back().payloadType & 0x7Fu);
    for (const RedBlock* b : kept) addBytes(out, b->data);
    addBytes(out, blocks.back().data);
    return out;
}

std::optional<std::vector<RedBlock>> readRed(ByteView p) {
    std::vector<RedBlock> blocks;
    std::vector<size_t> sizes;
    size_t at = 0;
    for (;;) {
        if (at >= p.size() || blocks.size() > 16) return std::nullopt;
        RedBlock b;
        b.payloadType = p[at] & 0x7F;
        if (!(p[at] & 0x80)) {
            ++at;
            blocks.push_back(b);
            break;
        }
        if (p.size() - at < 4) return std::nullopt;
        const uint32_t rest = get24(p.data() + at + 1);
        b.before = rest >> 10;
        sizes.push_back(rest & 0x3FF);
        blocks.push_back(b);
        at += 4;
    }
    for (size_t i = 0; i < sizes.size(); ++i) {
        if (sizes[i] > p.size() - at) return std::nullopt;
        blocks[i].data = p.subspan(at, sizes[i]);
        at += sizes[i];
    }
    blocks.back().data = p.subspan(at);
    return blocks;
}

}  // namespace bro::net::rtc
