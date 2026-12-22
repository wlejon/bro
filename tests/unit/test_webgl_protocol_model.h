#pragma once

// Bounded exhaustive concurrent protocol model checker for WebGL2 client/thread
// handoffs (src/webgl/client/webgl_ring.{h,cpp}, webgl_channel.{h,cpp},
// webgl_thread.{h,cpp}, webgl_wait.h, webgl_client.cpp):
//   - Sub-model A: Two-thread SPSC ring wrap + WebGLChannel::service() +
//     multi-step WebGLWaitWord Dekker handshake (`waiters++` -> `load word` ->
//     `hasWork` -> `wait(seen)` vs `store published` -> `load waiters` ->
//     `word++`) + Destroy teardown. Verifies:
//       1. Zero byte overlap / data corruption across lap wraps.
//       2. Exact FIFO record delivery of every encoded command before Destroy.
//       3. Deadlock & lost-wakeup freedom (including Op::Wrap-only ring
//          advances and Dekker store-buffer interleavings).
//   - Sub-model B: WebGLClient::endFrame(mayLag) double-buffered frontImages[2]
//     with explicit blocking wait state (`clientWaitingTarget`) so the client
//     cannot advance until `framesEnded >= target`. Verifies zero concurrent
//     read/write data race on `frontImages[seq % 2]` and zero stale pre-rebuild
//     front reads.
//   - Includes 6 non-tautological fault injections (including Bug W1 and
//     genuine Dekker store-buffer reordering).

#include <algorithm>
#include <array>
#include <cstdint>
#include <queue>
#include <string>
#include <unordered_set>
#include <vector>

namespace bro::webgl_model {

struct WebGLProtocolFaults {
    bool omit_notify_on_wrap_only_advance = false;  // real Bug W1 in webgl_channel.cpp!
    bool omit_wrap_free_guard = false;              // clobbers unread consumer tail on wrap
    bool omit_dekker_fence_check = false;           // store-buffer reordering in WebGLWaitWord
    bool omit_publish_before_full_wait = false;     // deadlocks waiting on unpublished bytes
    bool allow_double_lag_in_endframe = false;      // frontImages[seq % 2] data race
    bool allow_lag_across_rebuild = false;          // returns pre-attach/resize stale front
};

struct ModelCheckResult {
    bool safe = true;
    size_t statesVisited = 0;
    size_t terminalStates = 0;
    std::string violation;
    std::vector<std::string> trace;
};

namespace detail {

constexpr uint8_t kCap = 32;
constexpr uint8_t kMask = kCap - 1;
constexpr uint8_t kPublishEvery = 16;

constexpr uint8_t kOpWrap = 0xFE;
constexpr uint8_t kOpDestroy = 0xFD;

enum class ThreadPhase : uint8_t {
    Running = 0,
    AnnouncedWaiter = 1,  // waiters_ = 1, seenWord captured, about to check hasWork()
    Sleeping = 2,         // blocked in word_.wait(seenWord)
};

struct RingState {
    std::array<uint16_t, kCap / 8> slots{};
    uint16_t curPos = 0;
    uint16_t lastPublished = 0;
    uint16_t published = 0;
    uint16_t readPos = 0;

    // Dekker WebGLWaitWord state for work_
    uint8_t workWaiters = 0;
    uint8_t workWord = 0;
    uint8_t threadSeenWord = 0;
    ThreadPhase threadPhase = ThreadPhase::Running;
    // Set when clientPublish ran under `omit_dekker_fence_check` (simulating a store
    // buffer where client's store to `published` hasn't drained before reading `waiters`
    // and thread's store to `waiters` hasn't drained before reading `published`).
    bool storeBufferReordered = false;

    // Client state
    uint8_t nextSeq = 1;
    uint8_t pendingSize = 0;
    uint16_t waitReadSeen = 0;
    bool clientBlockedFull = false;
    bool clientDestroyedSent = false;
    bool clientWaitingDestroy = false;
    bool clientDone = false;

    // Channel state
    bool threadClosing = false;
    bool channelDestroyed = false;
    bool progressPendingWake = false;
    uint8_t nextExpectedSeq = 1;

    bool byteCorruption = false;
    bool orderViolation = false;

    uint64_t hash() const noexcept {
        uint64_t h = 14695981039346656037ULL;
        auto mix = [&](uint64_t v) {
            h ^= v;
            h *= 1099511628211ULL;
        };
        for (uint16_t s : slots) mix(s);
        mix(curPos);
        mix(lastPublished);
        mix(published);
        mix(readPos);
        mix(uint64_t(workWaiters) | (uint64_t(workWord) << 8) | (uint64_t(threadSeenWord) << 16) |
            (uint64_t(threadPhase) << 24) | (uint64_t(nextSeq) << 32) |
            (uint64_t(pendingSize) << 40) | (uint64_t(nextExpectedSeq) << 48));
        mix(waitReadSeen);
        uint64_t flags = (uint64_t(clientBlockedFull) << 0) |
                         (uint64_t(clientDestroyedSent) << 1) |
                         (uint64_t(clientWaitingDestroy) << 2) |
                         (uint64_t(clientDone) << 3) |
                         (uint64_t(threadClosing) << 4) |
                         (uint64_t(channelDestroyed) << 5) |
                         (uint64_t(progressPendingWake) << 6) |
                         (uint64_t(storeBufferReordered) << 7) |
                         (uint64_t(byteCorruption) << 8) |
                         (uint64_t(orderViolation) << 9);
        mix(flags);
        return h;
    }

    bool operator==(const RingState& o) const noexcept {
        return slots == o.slots && curPos == o.curPos && lastPublished == o.lastPublished &&
               published == o.published && readPos == o.readPos &&
               workWaiters == o.workWaiters && workWord == o.workWord &&
               threadSeenWord == o.threadSeenWord && threadPhase == o.threadPhase &&
               storeBufferReordered == o.storeBufferReordered &&
               nextSeq == o.nextSeq && pendingSize == o.pendingSize &&
               waitReadSeen == o.waitReadSeen && clientBlockedFull == o.clientBlockedFull &&
               clientDestroyedSent == o.clientDestroyedSent &&
               clientWaitingDestroy == o.clientWaitingDestroy &&
               clientDone == o.clientDone && threadClosing == o.threadClosing &&
               channelDestroyed == o.channelDestroyed &&
               progressPendingWake == o.progressPendingWake &&
               nextExpectedSeq == o.nextExpectedSeq &&
               byteCorruption == o.byteCorruption && orderViolation == o.orderViolation;
    }
};

struct RingHash {
    size_t operator()(const RingState& s) const noexcept { return static_cast<size_t>(s.hash()); }
};

inline bool isSlotUnreadByConsumer(const RingState& s, uint8_t slotIdx) noexcept {
    for (uint16_t p = s.readPos; p < s.curPos; p = static_cast<uint16_t>(p + 8u)) {
        if (((p & kMask) >> 3) == slotIdx) return true;
    }
    return false;
}

inline void writeSlotChecked(RingState& s, uint16_t pos, uint16_t val) noexcept {
    const uint8_t idx = static_cast<uint8_t>((pos & kMask) >> 3);
    if (isSlotUnreadByConsumer(s, idx)) s.byteCorruption = true;
    s.slots[idx] = val;
}

// Models WebGLRing::publish() -> WebGLWaitWord::notify():
//   1. published_.store(w, release)
//   2. seq_cst fence
//   3. if (waiters_.load() > 0) word_.fetch_add(1)
// Without the seq_cst fence (`omit_dekker_fence_check`), if the thread is mid-Dekker
// (AnnouncedWaiter, waiters_ == 1 in thread's store buffer), the client can observe
// stale waiters_ == 0 and skip bumping word_, while the thread observes stale
// published_ == readPos and enters Sleeping!
inline void clientPublish(RingState& s, const WebGLProtocolFaults& faults) noexcept {
    s.lastPublished = s.curPos;
    s.published = s.curPos;
    if (s.workWaiters > 0) {
        if (faults.omit_dekker_fence_check && s.threadPhase == ThreadPhase::AnnouncedWaiter) {
            // Reordered: client reads stale waiters_ == 0, skips word_++, thread misses published_!
            s.storeBufferReordered = true;
            return;
        }
        s.workWord = static_cast<uint8_t>(s.workWord + 1u);
    }
}

inline void clientTryEncode(RingState& s,
                            uint8_t bytes,
                            uint8_t opTag,
                            const WebGLProtocolFaults& faults) noexcept {
    const uint16_t w = s.curPos;
    const uint16_t r = s.readPos;
    const uint8_t freeBytes = static_cast<uint8_t>(kCap - (w - r));
    const uint8_t off = static_cast<uint8_t>(w & kMask);
    const uint8_t tail = static_cast<uint8_t>(kCap - off);

    if (tail < bytes) {
        if (freeBytes >= tail || faults.omit_wrap_free_guard) {
            if (tail > 0) {
                writeSlotChecked(s, w, static_cast<uint16_t>((uint16_t(kOpWrap) << 8) | 0u));
            }
            s.curPos = static_cast<uint16_t>(w + tail);
            const uint16_t w2 = s.curPos;
            const uint8_t free2 = static_cast<uint8_t>(kCap - (w2 - r));
            if (free2 >= bytes) {
                if (w2 - s.lastPublished >= kPublishEvery) clientPublish(s, faults);
                const uint8_t words = static_cast<uint8_t>(bytes / 8u);
                for (uint8_t k = 0; k < words; ++k) {
                    const uint16_t cell = (k == 0)
                                              ? static_cast<uint16_t>((uint16_t(opTag) << 8) | words)
                                              : static_cast<uint16_t>((uint16_t(opTag) << 8) | 0x80u | k);
                    writeSlotChecked(s, static_cast<uint16_t>(w2 + k * 8u), cell);
                }
                s.curPos = static_cast<uint16_t>(w2 + bytes);
                s.pendingSize = 0;
                s.clientBlockedFull = false;
                if (opTag == kOpDestroy) {
                    s.clientDestroyedSent = true;
                    clientPublish(s, faults);
                    s.clientWaitingDestroy = true;
                } else {
                    ++s.nextSeq;
                }
                return;
            }
            if (!faults.omit_publish_before_full_wait) clientPublish(s, faults);
            s.pendingSize = bytes;
            s.waitReadSeen = r;
            s.clientBlockedFull = true;
            return;
        }
        if (!faults.omit_publish_before_full_wait) clientPublish(s, faults);
        s.pendingSize = bytes;
        s.waitReadSeen = r;
        s.clientBlockedFull = true;
        return;
    }

    if (freeBytes >= bytes) {
        if (w - s.lastPublished >= kPublishEvery) clientPublish(s, faults);
        const uint8_t words = static_cast<uint8_t>(bytes / 8u);
        for (uint8_t k = 0; k < words; ++k) {
            const uint16_t cell = (k == 0)
                                      ? static_cast<uint16_t>((uint16_t(opTag) << 8) | words)
                                      : static_cast<uint16_t>((uint16_t(opTag) << 8) | 0x80u | k);
            writeSlotChecked(s, static_cast<uint16_t>(w + k * 8u), cell);
        }
        s.curPos = static_cast<uint16_t>(w + bytes);
        s.pendingSize = 0;
        s.clientBlockedFull = false;
        if (opTag == kOpDestroy) {
            s.clientDestroyedSent = true;
            clientPublish(s, faults);
            s.clientWaitingDestroy = true;
        } else {
            ++s.nextSeq;
        }
        return;
    }

    if (!faults.omit_publish_before_full_wait) clientPublish(s, faults);
    s.pendingSize = bytes;
    s.waitReadSeen = r;
    s.clientBlockedFull = true;
}

inline void threadService(RingState& s, const WebGLProtocolFaults& faults) noexcept {
    const uint16_t readBefore = s.readPos;
    uint16_t r = s.readPos;
    const uint16_t w = s.published;
    uint8_t n = 0;
    while (r < w) {
        const uint8_t off = static_cast<uint8_t>(r & kMask);
        const uint16_t hdr = s.slots[off >> 3];
        const uint8_t op = static_cast<uint8_t>(hdr >> 8);
        const uint8_t words = static_cast<uint8_t>(hdr & 0xFFu);
        if (op == kOpWrap) {
            r = static_cast<uint16_t>(r + (kCap - off));
            continue;
        }
        if (op == kOpDestroy) {
            if (words != 1u) s.byteCorruption = true;
            s.threadClosing = true;
            r = static_cast<uint16_t>(r + 8u);
            ++n;
            continue;
        }
        if (op != s.nextExpectedSeq || words == 0u || words > 3u) {
            s.orderViolation = true;
            break;
        }
        for (uint8_t k = 1; k < words; ++k) {
            const uint8_t pOff = static_cast<uint8_t>((r + k * 8u) & kMask);
            const uint16_t expect = static_cast<uint16_t>((uint16_t(op) << 8) | 0x80u | k);
            if (s.slots[pOff >> 3] != expect) s.byteCorruption = true;
        }
        ++s.nextExpectedSeq;
        r = static_cast<uint16_t>(r + static_cast<uint16_t>(words) * 8u);
        ++n;
    }
    s.readPos = r;
    const bool advanced = (s.readPos != readBefore);
    const bool shouldNotify = faults.omit_notify_on_wrap_only_advance ? (n > 0) : (n > 0 || advanced);
    if (shouldNotify && s.clientBlockedFull && s.readPos != s.waitReadSeen) {
        s.progressPendingWake = true;
    }
    if (s.threadClosing) s.channelDestroyed = true;
}

inline std::string checkRingInvariants(const RingState& s, uint8_t maxRecords) {
    if (s.byteCorruption) return "Ring buffer byte corruption / unread overwrite detected";
    if (s.orderViolation) return "Ring consumer observed out-of-order or corrupt record header";
    if (s.readPos > s.published || s.published > s.curPos) {
        return "Monotonic ring position invariant violated (read <= published <= cur)";
    }
    if (static_cast<uint16_t>(s.curPos - s.readPos) > kCap) {
        return "Ring occupancy exceeded capacity";
    }
    if (s.channelDestroyed) {
        if (s.nextExpectedSeq != static_cast<uint8_t>(maxRecords + 1u)) {
            return "Channel destroyed before all pre-Destroy records were replayed";
        }
        if (s.readPos != s.curPos) {
            return "Channel destroyed with unconsumed ring bytes remaining";
        }
    }
    const bool threadStuckSleeping =
        (s.threadPhase == ThreadPhase::Sleeping && s.workWord == s.threadSeenWord);
    if (s.clientBlockedFull && !s.progressPendingWake && threadStuckSleeping) {
        return "Deadlock / lost wakeup: client blocked on full ring while WebGLThread sleeps";
    }
    if (s.clientWaitingDestroy && !s.channelDestroyed && threadStuckSleeping) {
        return "Deadlock / lost wakeup: client awaiting Destroy while WebGLThread sleeps";
    }
    return {};
}

// --- Sub-model B: WebGLClient::endFrame(mayLag) frontImages[2] double-buffering ---

struct EndFrameState {
    uint8_t framesEncoded = 0;
    uint8_t rebuiltAt = 0;
    uint8_t framesEnded = 0;
    uint8_t writingSeq = 0;
    uint8_t clientWaitingTarget = 0;  // >0 while client is blocked inside progress.wait(framesEnded >= target)
    bool drewSinceEnd = false;
    bool clientReadingSlot0 = false;
    bool clientReadingSlot1 = false;
    bool dataRace = false;
    bool staleFrontRead = false;

    uint64_t hash() const noexcept {
        return uint64_t(framesEncoded) | (uint64_t(rebuiltAt) << 8) | (uint64_t(framesEnded) << 16) |
               (uint64_t(writingSeq) << 24) | (uint64_t(clientWaitingTarget) << 32) |
               (uint64_t(drewSinceEnd) << 40) | (uint64_t(clientReadingSlot0) << 41) |
               (uint64_t(clientReadingSlot1) << 42) | (uint64_t(dataRace) << 43) |
               (uint64_t(staleFrontRead) << 44);
    }

    bool operator==(const EndFrameState& o) const noexcept { return hash() == o.hash(); }
};

struct EndFrameHash {
    size_t operator()(const EndFrameState& s) const noexcept { return static_cast<size_t>(s.hash()); }
};

}  // namespace detail

inline ModelCheckResult exploreWebGLRingChannelModel(const WebGLProtocolFaults& faults,
                                                     uint8_t maxRecords = 4) {
    using namespace detail;
    ModelCheckResult res;
    RingState init;

    struct Node {
        RingState st;
        std::vector<std::string> trace;
    };

    std::unordered_set<RingState, RingHash> visited;
    std::queue<Node> q;
    visited.insert(init);
    q.push(Node{init, {}});

    while (!q.empty()) {
        Node cur = std::move(q.front());
        q.pop();
        ++res.statesVisited;

        if (cur.st.clientDone && cur.st.channelDestroyed) ++res.terminalStates;

        const std::string err = checkRingInvariants(cur.st, maxRecords);
        if (!err.empty()) {
            res.safe = false;
            res.violation = err;
            res.trace = std::move(cur.trace);
            return res;
        }

        auto pushNext = [&](RingState next, const std::string& label) {
            if (visited.insert(next).second) {
                auto tr = cur.trace;
                tr.push_back(label);
                q.push(Node{std::move(next), std::move(tr)});
            }
        };

        // --- Client transitions ---
        if (!cur.st.clientDone) {
            if (cur.st.clientBlockedFull) {
                if (cur.st.progressPendingWake && cur.st.readPos != cur.st.waitReadSeen) {
                    RingState nxt = cur.st;
                    nxt.progressPendingWake = false;
                    const uint8_t tag = (nxt.nextSeq <= maxRecords) ? nxt.nextSeq : kOpDestroy;
                    clientTryEncode(nxt, nxt.pendingSize, tag, faults);
                    pushNext(std::move(nxt), "ClientWakeRetry(" + std::to_string(cur.st.pendingSize) + ")");
                }
            } else if (cur.st.clientWaitingDestroy) {
                if (cur.st.channelDestroyed) {
                    RingState nxt = cur.st;
                    nxt.clientDone = true;
                    pushNext(std::move(nxt), "ClientDestroyComplete");
                }
            } else if (cur.st.nextSeq <= maxRecords) {
                for (uint8_t sz : {uint8_t{8}, uint8_t{16}, uint8_t{24}}) {
                    RingState nxt = cur.st;
                    clientTryEncode(nxt, sz, nxt.nextSeq, faults);
                    pushNext(std::move(nxt), "ClientEncode(seq=" + std::to_string(cur.st.nextSeq) +
                                                 ",sz=" + std::to_string(sz) + ")");
                }
            } else if (!cur.st.clientDestroyedSent) {
                RingState nxt = cur.st;
                clientTryEncode(nxt, 8, kOpDestroy, faults);
                pushNext(std::move(nxt), "ClientDestroy");
            }
        }

        // --- WebGLThread transitions (including 2-step Dekker sleepUnless) ---
        if (!cur.st.channelDestroyed) {
            if (cur.st.threadPhase == ThreadPhase::Running) {
                if (cur.st.published > cur.st.readPos) {
                    RingState nxt = cur.st;
                    threadService(nxt, faults);
                    pushNext(std::move(nxt), "ThreadService");
                } else {
                    // Step 1 of sleepUnless: waiters_.fetch_add(1), load seenWord
                    RingState nxt = cur.st;
                    nxt.workWaiters = 1;
                    nxt.threadSeenWord = nxt.workWord;
                    nxt.threadPhase = ThreadPhase::AnnouncedWaiter;
                    nxt.storeBufferReordered = false;
                    pushNext(std::move(nxt), "ThreadAnnounceWaiter");
                }
            } else if (cur.st.threadPhase == ThreadPhase::AnnouncedWaiter) {
                // Step 2 of sleepUnless: check hasWork(); if none (or stale under reordered fault), sleep!
                RingState nxt = cur.st;
                const bool seesWork = (nxt.published > nxt.readPos) && !nxt.storeBufferReordered;
                nxt.storeBufferReordered = false;
                if (seesWork) {
                    nxt.workWaiters = 0;
                    nxt.threadPhase = ThreadPhase::Running;
                    pushNext(std::move(nxt), "ThreadAbortSleepSawWork");
                } else {
                    nxt.threadPhase = ThreadPhase::Sleeping;
                    pushNext(std::move(nxt), "ThreadEnterSleep");
                }
            } else if (cur.st.threadPhase == ThreadPhase::Sleeping) {
                // Futex wait(seenWord) returns iff workWord != threadSeenWord
                if (cur.st.workWord != cur.st.threadSeenWord) {
                    RingState nxt = cur.st;
                    nxt.workWaiters = 0;
                    nxt.threadPhase = ThreadPhase::Running;
                    pushNext(std::move(nxt), "ThreadWakeFromFutex");
                }
            }
        }
    }

    return res;
}

inline ModelCheckResult exploreWebGLEndFrameDoubleBufferModel(const WebGLProtocolFaults& faults,
                                                              uint8_t maxFrames = 7) {
    using namespace detail;
    ModelCheckResult res;
    EndFrameState init;

    struct Node {
        EndFrameState st;
        std::vector<std::string> trace;
    };

    std::unordered_set<EndFrameState, EndFrameHash> visited;
    std::queue<Node> q;
    visited.insert(init);
    q.push(Node{init, {}});

    while (!q.empty()) {
        Node cur = std::move(q.front());
        q.pop();
        ++res.statesVisited;

        if (cur.st.dataRace) {
            res.safe = false;
            res.violation = "Data race on frontImages[seq % 2]: WebGLThread writing while JS client reads";
            res.trace = std::move(cur.trace);
            return res;
        }
        if (cur.st.staleFrontRead) {
            res.safe = false;
            res.violation = "Stale frontImages read from before attach/resize boundary";
            res.trace = std::move(cur.trace);
            return res;
        }

        auto pushNext = [&](EndFrameState next, const std::string& label) {
            if (visited.insert(next).second) {
                auto tr = cur.trace;
                tr.push_back(label);
                q.push(Node{std::move(next), std::move(tr)});
            }
        };

        // Client blocked inside endFrame()'s progress.wait(framesEnded >= target)
        if (cur.st.clientWaitingTarget > 0) {
            if (cur.st.framesEnded >= cur.st.clientWaitingTarget) {
                EndFrameState nxt = cur.st;
                nxt.clientWaitingTarget = 0;
                const uint8_t readSeq = nxt.framesEnded;
                if (readSeq <= nxt.rebuiltAt && nxt.framesEncoded > nxt.rebuiltAt) {
                    nxt.staleFrontRead = true;
                }
                const uint8_t slot = static_cast<uint8_t>(readSeq % 2u);
                if (slot == 0) nxt.clientReadingSlot0 = true;
                else nxt.clientReadingSlot1 = true;
                if (nxt.writingSeq != 0 && (nxt.writingSeq % 2u) == slot) {
                    nxt.dataRace = true;
                }
                pushNext(std::move(nxt), "ClientEndFrameWakeRead(got=" + std::to_string(readSeq) + ")");
            }
        } else if (cur.st.clientReadingSlot0 || cur.st.clientReadingSlot1) {
            EndFrameState nxt = cur.st;
            nxt.clientReadingSlot0 = false;
            nxt.clientReadingSlot1 = false;
            pushNext(std::move(nxt), "ClientFinishReadFront");
        } else if (cur.st.framesEncoded < maxFrames) {
            if (!cur.st.drewSinceEnd) {
                EndFrameState nxt = cur.st;
                nxt.drewSinceEnd = true;
                pushNext(std::move(nxt), "ClientDraw");
            }
            if (cur.st.framesEncoded > cur.st.rebuiltAt) {
                EndFrameState nxt = cur.st;
                nxt.rebuiltAt = nxt.framesEncoded;
                pushNext(std::move(nxt), "ClientResize");
            }
            for (bool mayLag : {false, true}) {
                const bool drew = (cur.st.framesEncoded == cur.st.rebuiltAt) || cur.st.drewSinceEnd;
                const uint8_t newEncoded = drew ? static_cast<uint8_t>(cur.st.framesEncoded + 1u)
                                                : cur.st.framesEncoded;
                uint8_t target = newEncoded;
                if (mayLag && drew) {
                    if (faults.allow_double_lag_in_endframe && target >= 2u &&
                        (target - 2u > cur.st.rebuiltAt || faults.allow_lag_across_rebuild)) {
                        target = static_cast<uint8_t>(target - 2u);
                    } else if (target >= 1u &&
                               (target - 1u > cur.st.rebuiltAt || faults.allow_lag_across_rebuild)) {
                        target = static_cast<uint8_t>(target - 1u);
                    }
                }
                EndFrameState nxt = cur.st;
                nxt.framesEncoded = newEncoded;
                nxt.drewSinceEnd = false;
                if (nxt.framesEnded >= target) {
                    const uint8_t readSeq = nxt.framesEnded;
                    if (readSeq <= nxt.rebuiltAt && newEncoded > nxt.rebuiltAt) {
                        nxt.staleFrontRead = true;
                    }
                    const uint8_t slot = static_cast<uint8_t>(readSeq % 2u);
                    if (slot == 0) nxt.clientReadingSlot0 = true;
                    else nxt.clientReadingSlot1 = true;
                    if (nxt.writingSeq != 0 && (nxt.writingSeq % 2u) == slot) {
                        nxt.dataRace = true;
                    }
                    pushNext(std::move(nxt), std::string("ClientEndFrameImm(lag=") + (mayLag ? "1" : "0") +
                                                 ",enc=" + std::to_string(newEncoded) +
                                                 ",got=" + std::to_string(readSeq) + ")");
                } else {
                    // Faithfully block inside endFrame() until framesEnded >= target!
                    nxt.clientWaitingTarget = target;
                    pushNext(std::move(nxt), std::string("ClientEndFrameBlock(lag=") + (mayLag ? "1" : "0") +
                                                 ",enc=" + std::to_string(newEncoded) +
                                                 ",wait=" + std::to_string(target) + ")");
                }
            }
        }

        // WebGLThread begins replaying next FrameEnd
        if (cur.st.writingSeq == 0 && cur.st.framesEnded < cur.st.framesEncoded) {
            EndFrameState nxt = cur.st;
            nxt.writingSeq = static_cast<uint8_t>(cur.st.framesEnded + 1u);
            const uint8_t slot = static_cast<uint8_t>(nxt.writingSeq % 2u);
            if ((slot == 0 && nxt.clientReadingSlot0) || (slot == 1 && nxt.clientReadingSlot1)) {
                nxt.dataRace = true;
            }
            pushNext(std::move(nxt), "ThreadBeginFrameEnd(" + std::to_string(nxt.writingSeq) + ")");
        }
        // WebGLThread publishes framesEnded
        if (cur.st.writingSeq != 0) {
            EndFrameState nxt = cur.st;
            nxt.framesEnded = nxt.writingSeq;
            nxt.writingSeq = 0;
            pushNext(std::move(nxt), "ThreadPublishFrameEnd(" + std::to_string(nxt.framesEnded) + ")");
        }
    }

    return res;
}

}  // namespace bro::webgl_model
