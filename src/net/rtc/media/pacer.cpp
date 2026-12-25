#include "net/rtc/media/pacer.h"

#include <algorithm>
#include <limits>
#include <utility>

namespace bro::net::rtc {

namespace {

constexpr Micros kNever = std::numeric_limits<Micros>::max();
constexpr Micros kBehind = 5'000;             // made up for when the thread comes late
constexpr double kLongestQueue = 1.0;         // seconds; more, and it goes out faster
constexpr double kLeast = 100;                // kbit/s
constexpr size_t kPadding = 1000;             // bytes of one packet of it

}  // namespace

bool Pacer::empty() const {
    return std::all_of(queues_.begin(), queues_.end(), [](const auto& q) { return q.empty(); });
}

double Pacer::rate() const {
    const double drain = static_cast<double>(bytes_) * 8 / 1000 / kLongestQueue;
    return std::max({kbps_ * kFaster, drain, kLeast});
}

Micros Pacer::queueTime() const { return static_cast<Micros>(static_cast<double>(bytes_) * 8000.0 / rate()); }

void Pacer::push(PacedPacket p, Micros now) {
    p.queuedAt = now;
    bytes_ += p.bytes;
    starved_ = false;
    std::deque<PacedPacket>& q = queueOf(p.kind);
    if (p.kind != PaceClass::Picture || q.empty() || q.back().priority >= p.priority) {
        q.push_back(std::move(p));
        return;
    }
    // Ahead of those that matter less, behind its own.
    const auto at = std::find_if(q.begin(), q.end(), [&](const PacedPacket& o) { return o.priority < p.priority; });
    q.insert(at, std::move(p));
}

void Pacer::probe(const ProbePlan& plan) {
    if (probes_.size() < 4) probes_.push_back({plan});
}

Pacer::Next Pacer::next(Micros now) {
    Next out;
    // Sound is little, and is late already. It counts, but it does not wait.
    std::deque<PacedPacket>& sound = queueOf(PaceClass::Sound);
    const auto take = [&](std::deque<PacedPacket>& q) {
        PacedPacket p = std::move(q.front());
        q.pop_front();
        bytes_ -= p.bytes;
        waited_ += static_cast<double>(now - p.queuedAt) / 1e6;
        return p;
    };
    if (!sound.empty()) {
        out.packet = take(sound);
        return out;
    }
    if (now < at_) return out;
    if (!probes_.empty()) out.probe = probes_.front().plan.id;
    for (const PaceClass c : {PaceClass::Again, PaceClass::Picture, PaceClass::Repair}) {
        std::deque<PacedPacket>& q = queueOf(c);
        if (q.empty()) continue;
        out.packet = take(q);
        return out;
    }
    if (!probes_.empty() && !starved_) out.padding = kPadding;
    return out;
}

void Pacer::sent(size_t bytes, int probe, Micros now) {
    double kbps = rate();
    if (probe && !probes_.empty() && probes_.front().plan.id == probe) {
        Probing& p = probes_.front();
        if (!p.begun) {
            p.begun = true;
            at_ = now;
        }
        kbps = p.plan.kbps;
        p.sent += bytes;
        ++p.packets;
        if (p.sent >= p.plan.leastBytes && p.packets >= p.plan.leastPackets) probes_.pop_front();
    }
    const auto takes = static_cast<Micros>(static_cast<double>(bytes) * 8000.0 / kbps);
    at_ = std::max(at_, now - kBehind) + takes;
}

void Pacer::noPadding() {
    // One that has begun is broken; another waits for something to be sent.
    if (!probes_.empty() && probes_.front().begun) probes_.pop_front();
    starved_ = true;
}

Micros Pacer::wake() const {
    if (!queues_[static_cast<size_t>(PaceClass::Sound)].empty()) return 0;
    return empty() && (probes_.empty() || starved_) ? kNever : at_;
}

void Pacer::clear(uint32_t transceiver) {
    for (auto& q : queues_)
        for (auto it = q.begin(); it != q.end();) {
            if (it->transceiver != transceiver) {
                ++it;
                continue;
            }
            bytes_ -= it->bytes;
            it = q.erase(it);
        }
}

}  // namespace bro::net::rtc
