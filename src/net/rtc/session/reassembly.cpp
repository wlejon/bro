#include "net/rtc/session/reassembly.h"

#include <iterator>
#include <utility>

namespace bro::net::rtc::sctp {

size_t Reassembly::Runs::cost() const {
    size_t sum = 0;
    for (const auto& [at, run] : all) sum += run.cost();
    return sum;
}

Reassembly::Result Reassembly::join(Runs& runs, const Fragment& f, bool& complete, Message& message) {
    complete = false;
    auto& all = runs.all;
    auto next = all.upper_bound(f.index);
    auto prev = next == all.begin() ? all.end() : std::prev(next);
    if (prev != all.end() && f.index < prev->first + prev->second.pieces.size()) return Result::Invalid;

    const bool toPrev = prev != all.end() && f.index == prev->first + prev->second.pieces.size() &&
                        !prev->second.pieces.back().last && !f.first;
    const bool toNext = next != all.end() && next->first == f.index + 1 && !f.last &&
                        !next->second.pieces.front().first;

    Piece piece;
    piece.data.assign(f.payload.begin(), f.payload.end());
    piece.ppid = f.ppid;
    piece.first = f.first;
    piece.last = f.last;
    buffered_ += f.payload.size() + kOverhead;

    auto at = all.end();
    if (toPrev) {
        prev->second.bytes += piece.data.size();
        prev->second.pieces.push_back(std::move(piece));
        at = prev;
        if (toNext) {
            Run& left = prev->second;
            Run& right = next->second;
            // The shorter one is moved, so that no order of arrival is slow.
            if (right.pieces.size() <= left.pieces.size()) {
                for (Piece& p : right.pieces) left.pieces.push_back(std::move(p));
                left.bytes += right.bytes;
                all.erase(next);
            } else {
                for (auto p = left.pieces.rbegin(); p != left.pieces.rend(); ++p) {
                    right.pieces.push_front(std::move(*p));
                }
                right.bytes += left.bytes;
                const uint64_t start = prev->first;
                auto node = all.extract(next);
                all.erase(prev);
                node.key() = start;
                at = all.insert(std::move(node)).position;
            }
        }
    } else if (toNext) {
        next->second.bytes += piece.data.size();
        next->second.pieces.push_front(std::move(piece));
        auto node = all.extract(next);
        node.key() = f.index;
        at = all.insert(std::move(node)).position;
    } else {
        Run run;
        run.bytes = piece.data.size();
        run.pieces.push_back(std::move(piece));
        at = all.emplace(f.index, std::move(run)).first;
    }

    Run& run = at->second;
    if (run.bytes > maxMessage_) return Result::TooLarge;
    if (!run.pieces.front().first || !run.pieces.back().last) return Result::Ok;

    complete = true;
    message.stream = f.stream;
    message.ppid = run.pieces.front().ppid;
    if (run.pieces.size() == 1) {
        message.data = std::move(run.pieces.front().data);
    } else {
        message.data.reserve(run.bytes);
        for (const Piece& p : run.pieces) message.data.insert(message.data.end(), p.data.begin(), p.data.end());
    }
    buffered_ -= run.bytes + run.pieces.size() * kOverhead;
    all.erase(at);
    return Result::Ok;
}

Reassembly::Result Reassembly::add(const Fragment& f) {
    Stream& stream = streams_[f.stream];
    bool complete = false;
    Message message;

    if (f.unordered) {
        if (!interleaved_) {
            const Result result = join(stream.unordered, f, complete, message);
            if (complete) ready_.push_back(std::move(message));
            return result;
        }
        Runs& runs = stream.unorderedByMid[f.mid];
        const Result result = join(runs, f, complete, message);
        if (complete) {
            buffered_ -= runs.cost();
            stream.unorderedByMid.erase(f.mid);
            ready_.push_back(std::move(message));
        }
        return result;
    }

    // Without interleaving the number of a message has 16 bits.
    const int64_t ahead = interleaved_
                              ? static_cast<int64_t>(static_cast<int32_t>(f.mid - static_cast<uint32_t>(stream.next)))
                              : static_cast<int64_t>(static_cast<int16_t>(
                                    static_cast<uint16_t>(f.mid) - static_cast<uint16_t>(stream.next)));
    if (ahead < 0) return Result::Ok;  // given out or given up already
    const uint64_t number = stream.next + static_cast<uint64_t>(ahead);

    Waiting& waiting = stream.ordered[number];
    if (waiting.complete) return Result::Invalid;
    const Result result = join(waiting.runs, f, complete, message);
    if (complete) {
        buffered_ -= waiting.runs.cost();
        waiting.runs.all.clear();
        waiting.complete = true;
        waiting.message = std::move(message);
        buffered_ += waiting.cost();
        giveOut(stream);
    }
    return result;
}

void Reassembly::giveOut(Stream& stream) {
    while (!stream.ordered.empty()) {
        const auto it = stream.ordered.begin();
        if (it->first != stream.next || !it->second.complete) return;
        buffered_ -= it->second.cost();
        ready_.push_back(std::move(it->second.message));
        stream.ordered.erase(it);
        ++stream.next;
    }
}

void Reassembly::skip(uint16_t id, uint32_t mid, bool unordered) {
    Stream& stream = streams_[id];
    if (unordered) {
        for (auto it = stream.unorderedByMid.begin(); it != stream.unorderedByMid.end();) {
            if (static_cast<int32_t>(mid - it->first) >= 0) {
                buffered_ -= it->second.cost();
                it = stream.unorderedByMid.erase(it);
            } else {
                ++it;
            }
        }
        return;
    }
    const int64_t ahead = interleaved_
                              ? static_cast<int64_t>(static_cast<int32_t>(mid - static_cast<uint32_t>(stream.next)))
                              : static_cast<int64_t>(static_cast<int16_t>(static_cast<uint16_t>(mid) -
                                                                          static_cast<uint16_t>(stream.next)));
    if (ahead < 0) return;
    const uint64_t last = stream.next + static_cast<uint64_t>(ahead);
    while (!stream.ordered.empty() && stream.ordered.begin()->first <= last) {
        const auto it = stream.ordered.begin();
        buffered_ -= it->second.cost();
        if (it->second.complete) ready_.push_back(std::move(it->second.message));
        stream.ordered.erase(it);
    }
    stream.next = last + 1;
    giveOut(stream);
}

void Reassembly::skipUnorderedTo(uint64_t tsn) {
    for (auto& [id, stream] : streams_) {
        auto& all = stream.unordered.all;
        while (!all.empty() && all.begin()->first <= tsn) {
            buffered_ -= all.begin()->second.cost();
            all.erase(all.begin());
        }
    }
}

void Reassembly::drop(Stream& stream) {
    for (const auto& [number, waiting] : stream.ordered) buffered_ -= waiting.cost();
    buffered_ -= stream.unordered.cost();
    for (const auto& [mid, runs] : stream.unorderedByMid) buffered_ -= runs.cost();
    stream = Stream{};
}

void Reassembly::reset(std::span<const uint16_t> streams) {
    if (streams.empty()) {
        for (auto& [id, stream] : streams_) drop(stream);
        streams_.clear();
        return;
    }
    for (const uint16_t id : streams) {
        const auto it = streams_.find(id);
        if (it == streams_.end()) continue;
        drop(it->second);
        streams_.erase(it);
    }
}

std::vector<Message> Reassembly::take() { return std::exchange(ready_, {}); }

}  // namespace bro::net::rtc::sctp
