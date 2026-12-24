// Content-Addressed Rollback Networking backed by `bro.timeline` + `brocas` BLAKE3 CAS:
//   `timeline.createRollbackSession(tickFn, opts?)`
//
// Unifies deterministic multiplayer rollback with `bro.timeline`'s BLAKE3 Merkle DAG:
//   - Structural sharing across rollback frames (unchanged subsystem blobs deduplicate)
//   - Automatic prediction, rollback via `doRestore`, and resimulation on remote input arrival
//   - O(log N) cryptographic desync bisection (`bisectDesync`) + structural track/body diffing
//   - Incremental tamper-checked mid-match late join (`exportJoinDelta` / `applyJoinDelta`)
//   - 3-way non-conflicting track reconciliation (`reconcileBranch`)

#include "bronze_host/native_timeline_internal.h"

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <map>
#include <memory>
#include <string>
#include <vector>

namespace bro::bronze_host::timeline_detail {

namespace {

inline constexpr uint32_t kTimelineRollbackTag = 0x544C5242u; // 'TLRB'

struct FrameRecord {
    uint32_t frame = 0;
    std::string commitHash;
    std::vector<int32_t> inputs;
    std::vector<uint8_t> confirmed;
    // Hashes peers reported for this frame, compared once the frame is confirmed.
    std::vector<std::string> peerHashes;

    bool allConfirmed() const {
        return std::all_of(confirmed.begin(), confirmed.end(), [](uint8_t c) { return c != 0; });
    }
};

struct TimelineRollbackState {
    uint32_t tag = kTimelineRollbackTag;
    ev::Persistent timelineJs;
    ev::Persistent tickFn;
    uint32_t playerCount = 2;
    uint32_t localPlayerId = 0;
    uint32_t maxRollbackFrames = 128;
    uint32_t currentFrame = 0;
    // Every frame up to and including this one has confirmed inputs for all players,
    // so its commit hash is final and comparable with a peer's.
    uint32_t confirmedThrough = 0;
    uint32_t rollbackCount = 0;
    uint64_t totalFramesResimulated = 0;
    bool desyncDetected = false;
    std::string initialHash;
    std::map<uint32_t, FrameRecord> frames;
    std::vector<int32_t> lastConfirmedInput;
    // The frame each player's lastConfirmedInput came from: an input that arrives late, for an
    // older frame, does not replace a newer one as the prediction.
    std::vector<uint32_t> lastConfirmedFrame;
    // A frame dropped from the window before all its inputs were confirmed: no later frame's
    // hash can be compared with a peer's any more (stats().hashCheckStalled).
    bool hashCheckStalled = false;

    void noteConfirmed(uint32_t player, uint32_t frame, int32_t input) {
        if (player >= lastConfirmedInput.size()) return;
        if (lastConfirmedFrame.size() != lastConfirmedInput.size()) lastConfirmedFrame.assign(lastConfirmedInput.size(), 0);
        if (frame < lastConfirmedFrame[player]) return;
        lastConfirmedFrame[player] = frame;
        lastConfirmedInput[player] = input;
    }

    HostTimeline* timeline() const {
        return unwrapTimeline(timelineJs.get(), "TimelineRollbackSession");
    }
};

ev::HostClass g_tlRollbackClass;

TimelineRollbackState* unwrapRb(Value self, const char* fn) {
    auto* st = static_cast<TimelineRollbackState*>(g_tlRollbackClass.unwrap(self));
    if (!st || st->tag != kTimelineRollbackTag) {
        ev::throwTypeError(std::string(fn) + ": invalid TimelineRollbackSession");
        return nullptr;
    }
    return st;
}

uint32_t hashLow32(const std::string& hex) {
    if (hex.size() < 8) return 0;
    uint32_t out = 0;
    for (int i = 0; i < 8; ++i) {
        const char c = hex[static_cast<size_t>(i)];
        uint32_t nib = 0;
        if (c >= '0' && c <= '9') nib = static_cast<uint32_t>(c - '0');
        else if (c >= 'a' && c <= 'f') nib = static_cast<uint32_t>(10 + c - 'a');
        else if (c >= 'A' && c <= 'F') nib = static_cast<uint32_t>(10 + c - 'A');
        out = (out << 4) | nib;
    }
    return out;
}

Value makeI32ArrayJs(const std::vector<int32_t>& v) {
    ev::Persistent arr(ev::makeArray(static_cast<uint32_t>(v.size())));
    for (size_t i = 0; i < v.size(); ++i) {
        arr.set(ev::setElement(arr.get(), static_cast<uint32_t>(i), ev::fromDouble(static_cast<double>(v[i]))));
    }
    return arr.get();
}

bool simulateSingleFrame(TimelineRollbackState& rb, HostTimeline& tl, uint32_t frame,
                         const std::vector<int32_t>& inputs, std::string& outHash,
                         bool& threw, Value& exc, std::string& err) {
    ev::Persistent inArr(makeI32ArrayJs(inputs));
    Value argv[2] = {inArr.get(), ev::fromDouble(static_cast<double>(frame))};
    auto r = ev::call(rb.tickFn.get(), ev::undefined(), std::span<const Value>(argv, 2));
    if (r.thrown) {
        threw = true;
        exc = r.value;
        return false;
    }
    return doCheckpoint(tl, "frame:" + std::to_string(frame), outHash, threw, exc, err, frame);
}

// A frame's commit hash chains every earlier frame, so a peer's hash for frame f is
// only comparable once frames 1..f all have confirmed inputs for every player. Move
// the watermark over simulated, fully confirmed frames, then compare the peer hashes
// stored at or below it. A frame evicted before it was confirmed stops the watermark.
void checkConfirmedPeerHashes(TimelineRollbackState& rb) {
    for (;;) {
        const uint32_t f = rb.confirmedThrough + 1;
        if (f > rb.currentFrame) break;
        auto it = rb.frames.find(f);
        if (it == rb.frames.end() || !it->second.allConfirmed()) break;
        rb.confirmedThrough = f;
    }
    for (auto& [f, rec] : rb.frames) {
        if (f > rb.confirmedThrough) break;
        for (const std::string& ph : rec.peerHashes) {
            if (ph != rec.commitHash) rb.desyncDetected = true;
        }
        rec.peerHashes.clear();
    }
}

void pruneOldFrames(TimelineRollbackState& rb) {
    if (rb.maxRollbackFrames == 0) return;
    while (rb.frames.size() > static_cast<size_t>(rb.maxRollbackFrames) + 2) {
        if (rb.frames.begin()->first > rb.confirmedThrough) rb.hashCheckStalled = true;
        rb.frames.erase(rb.frames.begin());
    }
}

Value js_rbAdvanceFrame(Value self, std::span<const Value> a) {
    auto* rb = unwrapRb(self, "TimelineRollbackSession.advanceFrame");
    if (!rb) return ev::undefined();
    HostTimeline* tl = rb->timeline();
    if (!tl) return ev::undefined();

    const uint32_t nextFrame = rb->currentFrame + 1;
    std::vector<int32_t> inputs = rb->lastConfirmedInput;
    std::vector<uint8_t> confirmed(rb->playerCount, 0);

    // Preserve any remote inputs (and peer hash) already buffered for `nextFrame`
    std::vector<std::string> bufferedPeerHashes;
    if (auto it = rb->frames.find(nextFrame); it != rb->frames.end()) {
        bufferedPeerHashes = std::move(it->second.peerHashes);
        for (uint32_t p = 0; p < rb->playerCount; ++p) {
            if (p < it->second.confirmed.size() && it->second.confirmed[p]) {
                inputs[p] = it->second.inputs[p];
                confirmed[p] = 1;
            }
        }
    }

    if (!a.empty()) {
        if (ev::isNumber(a[0])) {
            const int32_t localIn = static_cast<int32_t>(ev::toDouble(a[0]));
            if (rb->localPlayerId < rb->playerCount) {
                inputs[rb->localPlayerId] = localIn;
                confirmed[rb->localPlayerId] = 1;
                rb->noteConfirmed(rb->localPlayerId, nextFrame, localIn);
            }
        } else if (ev::isArray(a[0])) {
            const uint32_t n = std::min<uint32_t>(rb->playerCount, jsArrayLen(a[0]));
            for (uint32_t p = 0; p < n; ++p) {
                Value el = ev::getElement(a[0], p);
                if (ev::isNumber(el)) {
                    inputs[p] = static_cast<int32_t>(ev::toDouble(el));
                    confirmed[p] = 1;
                    rb->noteConfirmed(p, nextFrame, inputs[p]);
                }
            }
        }
    }

    std::string hash;
    bool threw = false;
    Value exc = ev::undefined();
    std::string err;
    if (!simulateSingleFrame(*rb, *tl, nextFrame, inputs, hash, threw, exc, err)) {
        return threw ? ev::throwValue(exc) : ev::throwError(err);
    }

    rb->currentFrame = nextFrame;
    rb->frames[nextFrame] = FrameRecord{nextFrame, hash, inputs, confirmed, std::move(bufferedPeerHashes)};
    checkConfirmedPeerHashes(*rb);
    pruneOldFrames(*rb);

    ObjectBuilder out;
    out.set("frame", ev::fromDouble(static_cast<double>(nextFrame)));
    out.set("hash", ev::fromUtf8(hash));
    out.set("checksumLow32", ev::fromDouble(static_cast<double>(hashLow32(hash))));
    out.set("inputs", makeI32ArrayJs(inputs));
    return out.get();
}

Value js_rbReceiveRemoteInput(Value self, std::span<const Value> a) {
    auto* rb = unwrapRb(self, "TimelineRollbackSession.receiveRemoteInput");
    if (!rb) return ev::undefined();
    HostTimeline* tl = rb->timeline();
    if (!tl) return ev::undefined();
    if (a.size() < 3 || !ev::isNumber(a[0]) || !ev::isNumber(a[1]) || !ev::isNumber(a[2])) {
        return ev::throwTypeError("receiveRemoteInput(frame, playerId, input, peerHash?)");
    }
    const uint32_t frame = static_cast<uint32_t>(std::max(0.0, ev::toDouble(a[0])));
    const uint32_t player = static_cast<uint32_t>(std::max(0.0, ev::toDouble(a[1])));
    const int32_t input = static_cast<int32_t>(ev::toDouble(a[2]));
    const std::string peerHash = (a.size() >= 4 && ev::isString(a[3])) ? ev::toUtf8(a[3]) : "";

    if (player >= rb->playerCount) {
        return ev::throwRangeError("receiveRemoteInput: playerId out of range");
    }

    // Future input arrives before we simulated that frame: buffer it
    if (frame > rb->currentFrame) {
        rb->noteConfirmed(player, frame, input);
        auto& rec = rb->frames[frame];
        if (rec.inputs.size() != rb->playerCount) {
            rec.frame = frame;
            rec.inputs = rb->lastConfirmedInput;
            rec.confirmed.assign(rb->playerCount, 0);
        }
        rec.inputs[player] = input;
        rec.confirmed[player] = 1;
        if (!peerHash.empty()) rec.peerHashes.push_back(peerHash);
        ObjectBuilder out;
        out.set("rolledBack", ev::fromBool(false));
        out.set("framesResimulated", ev::fromDouble(0.0));
        out.set("currentFrame", ev::fromDouble(static_cast<double>(rb->currentFrame)));
        out.set("currentHash", ev::fromUtf8(tl->headHash));
        out.set("desyncDetected", ev::fromBool(rb->desyncDetected));
        return out.get();
    }

    auto it = rb->frames.find(frame);
    if (it == rb->frames.end()) {
        return ev::throwRangeError("receiveRemoteInput: frame outside rollback window");
    }

    const bool predictedMismatch = (it->second.inputs[player] != input);
    // Find the state to roll back to before changing anything, so a refused call leaves the session as it was.
    std::string baseHash;
    if (predictedMismatch) {
        if (frame <= 1) {
            baseHash = rb->initialHash;
        } else {
            auto prevIt = rb->frames.find(frame - 1);
            if (prevIt == rb->frames.end()) {
                return ev::throwRangeError("receiveRemoteInput: parent frame evicted from rollback window");
            }
            baseHash = prevIt->second.commitHash;
        }
    }

    rb->noteConfirmed(player, frame, input);
    it->second.inputs[player] = input;
    it->second.confirmed[player] = 1;
    if (!peerHash.empty()) it->second.peerHashes.push_back(peerHash);

    bool rolledBack = false;
    uint32_t resimCount = 0;

    if (predictedMismatch) {
        // Restore state to parent frame (frame - 1) via BLAKE3 CAS timeline
        uint32_t restoredTracks = 0;
        bool threw = false;
        Value exc = ev::undefined();
        std::string err;
        if (!doRestore(*tl, baseHash, restoredTracks, threw, exc, err)) {
            return threw ? ev::throwValue(exc) : ev::throwError(err);
        }

        // Propagate updated player prediction forward to unconfirmed frames and resimulate
        for (uint32_t f = frame; f <= rb->currentFrame; ++f) {
            auto fit = rb->frames.find(f);
            if (fit == rb->frames.end()) break;
            if (f > frame && !fit->second.confirmed[player]) {
                fit->second.inputs[player] = input;
            }
            std::string newHash;
            if (!simulateSingleFrame(*rb, *tl, f, fit->second.inputs, newHash, threw, exc, err)) {
                return threw ? ev::throwValue(exc) : ev::throwError(err);
            }
            fit->second.commitHash = newHash;
            ++resimCount;
        }
        rolledBack = true;
        rb->rollbackCount += 1;
        rb->totalFramesResimulated += resimCount;
    }

    checkConfirmedPeerHashes(*rb);

    ObjectBuilder out;
    out.set("rolledBack", ev::fromBool(rolledBack));
    out.set("framesResimulated", ev::fromDouble(static_cast<double>(resimCount)));
    out.set("currentFrame", ev::fromDouble(static_cast<double>(rb->currentFrame)));
    out.set("currentHash", ev::fromUtf8(tl->headHash));
    out.set("desyncDetected", ev::fromBool(rb->desyncDetected));
    return out.get();
}

Value js_rbFrameHash(Value self, std::span<const Value> a) {
    auto* rb = unwrapRb(self, "TimelineRollbackSession.frameHash");
    if (!rb) return ev::undefined();
    const uint32_t frame = (!a.empty() && ev::isNumber(a[0])) ? static_cast<uint32_t>(ev::toDouble(a[0])) : rb->currentFrame;
    if (frame == 0) return ev::fromUtf8(rb->initialHash);
    auto it = rb->frames.find(frame);
    if (it == rb->frames.end()) return ev::null();
    return ev::fromUtf8(it->second.commitHash);
}

// O(log N) Cryptographic Desync Bisection:
//   bisectDesync(queryPeerHashFnOrMap) -> { desynced, firstBadFrame, lastGoodFrame, queriesUsed, localHash, peerHash }
Value js_rbBisectDesync(Value self, std::span<const Value> a) {
    auto* rb = unwrapRb(self, "TimelineRollbackSession.bisectDesync");
    if (!rb) return ev::undefined();
    if (a.empty()) return ev::throwTypeError("bisectDesync: expects queryPeerHash(frame) function or hash map");

    std::vector<uint32_t> frameNums;
    frameNums.reserve(rb->frames.size() + 1);
    frameNums.push_back(0);
    for (const auto& [f, _] : rb->frames) {
        if (f <= rb->currentFrame) frameNums.push_back(f);
    }

    uint32_t queries = 0;
    auto getLocal = [&](uint32_t f) -> std::string {
        if (f == 0) return rb->initialHash;
        auto it = rb->frames.find(f);
        return it != rb->frames.end() ? it->second.commitHash : "";
    };
    auto queryPeer = [&](uint32_t f, std::string& outH, bool& threw, Value& exc) -> bool {
        ++queries;
        if (ev::isFunction(a[0])) {
            Value arg = ev::fromDouble(static_cast<double>(f));
            auto r = ev::call(a[0], ev::undefined(), std::span<const Value>(&arg, 1));
            if (r.thrown) { threw = true; exc = r.value; return false; }
            outH = ev::isString(r.value) ? ev::toUtf8(r.value) : "";
            return true;
        }
        if (ev::isObject(a[0])) {
            Value v = ev::getProperty(a[0], std::to_string(f).c_str());
            outH = ev::isString(v) ? ev::toUtf8(v) : "";
            return true;
        }
        outH.clear();
        return true;
    };

    bool threw = false;
    Value exc = ev::undefined();
    std::string lastPeerH;
    const uint32_t lastFrame = frameNums.back();
    if (!queryPeer(lastFrame, lastPeerH, threw, exc)) return ev::throwValue(exc);
    if (lastPeerH == getLocal(lastFrame)) {
        ObjectBuilder out;
        out.set("desynced", ev::fromBool(false));
        out.set("firstBadFrame", ev::fromDouble(-1.0));
        out.set("lastGoodFrame", ev::fromDouble(static_cast<double>(lastFrame)));
        out.set("queriesUsed", ev::fromDouble(static_cast<double>(queries)));
        out.set("localHash", ev::fromUtf8(getLocal(lastFrame)));
        out.set("peerHash", ev::fromUtf8(lastPeerH));
        return out.get();
    }

    // Binary search for the smallest index in frameNums where peerHash != localHash
    size_t lo = 0, hi = frameNums.size() - 1;
    std::string badPeerHash = lastPeerH;
    while (lo < hi) {
        const size_t mid = lo + (hi - lo) / 2;
        std::string midPeerH;
        if (!queryPeer(frameNums[mid], midPeerH, threw, exc)) return ev::throwValue(exc);
        if (midPeerH == getLocal(frameNums[mid])) {
            lo = mid + 1;
        } else {
            hi = mid;
            badPeerHash = midPeerH;
        }
    }

    const uint32_t badFrame = frameNums[lo];
    const int64_t goodFrame = (lo > 0) ? static_cast<int64_t>(frameNums[lo - 1]) : -1;
    rb->desyncDetected = true;

    ObjectBuilder out;
    out.set("desynced", ev::fromBool(true));
    out.set("firstBadFrame", ev::fromDouble(static_cast<double>(badFrame)));
    out.set("lastGoodFrame", ev::fromDouble(static_cast<double>(goodFrame)));
    out.set("queriesUsed", ev::fromDouble(static_cast<double>(queries)));
    out.set("localHash", ev::fromUtf8(getLocal(badFrame)));
    out.set("peerHash", ev::fromUtf8(badPeerHash));
    return out.get();
}

Value js_rbExportJoinDelta(Value self, std::span<const Value> a) {
    auto* rb = unwrapRb(self, "TimelineRollbackSession.exportJoinDelta");
    if (!rb) return ev::undefined();
    // Delegate binary BTL1 delta creation directly to Timeline.exportDelta({ knownHashes })
    Value exportFn = ev::getProperty(rb->timelineJs.get(), "exportDelta");
    ev::ObjectBuilder expOpts;
    if (!a.empty() && ev::isArray(a[0])) expOpts.set("knownHashes", a[0]);
    expOpts.set("includeBranches", ev::fromBool(true));
    Value arg = expOpts.get();
    auto r = ev::call(exportFn, rb->timelineJs.get(), std::span<const Value>(&arg, 1));
    if (r.thrown) return ev::throwValue(r.value);

    ev::Persistent framesArr(ev::makeArray(static_cast<uint32_t>(rb->frames.size())));
    uint32_t idx = 0;
    for (const auto& [f, rec] : rb->frames) {
        ObjectBuilder fo;
        fo.set("frame", ev::fromDouble(static_cast<double>(f)));
        fo.set("hash", ev::fromUtf8(rec.commitHash));
        fo.set("inputs", makeI32ArrayJs(rec.inputs));
        ev::Persistent confArr(ev::makeArray(static_cast<uint32_t>(rec.confirmed.size())));
        for (size_t p = 0; p < rec.confirmed.size(); ++p) {
            confArr.set(ev::setElement(confArr.get(), static_cast<uint32_t>(p), ev::fromBool(rec.confirmed[p] != 0)));
        }
        fo.set("confirmed", confArr.get());
        framesArr.set(ev::setElement(framesArr.get(), idx++, fo.get()));
    }

    ObjectBuilder pkt;
    pkt.set("currentFrame", ev::fromDouble(static_cast<double>(rb->currentFrame)));
    pkt.set("initialHash", ev::fromUtf8(rb->initialHash));
    pkt.set("playerCount", ev::fromDouble(static_cast<double>(rb->playerCount)));
    pkt.set("delta", r.value);
    pkt.set("frames", framesArr.get());
    return pkt.get();
}

Value js_rbApplyJoinDelta(Value self, std::span<const Value> a) {
    ev::Persistent selfP(self);
    auto* rb = unwrapRb(self, "TimelineRollbackSession.applyJoinDelta");
    if (!rb) return ev::undefined();
    HostTimeline* tl = rb->timeline();
    if (!tl) return ev::undefined();
    if (a.empty() || !ev::isObject(a[0])) {
        return ev::throwTypeError("applyJoinDelta(packet): join packet object required");
    }
    ev::Persistent pkt(a[0]);

    // Validate the packet's shape before applying anything.
    Value pc = ev::getProperty(pkt.get(), "playerCount");
    if (!ev::isNumber(pc) || static_cast<uint32_t>(ev::toDouble(pc)) != rb->playerCount) {
        return ev::throwError("applyJoinDelta: packet playerCount does not match this session's " +
                              std::to_string(rb->playerCount));
    }
    Value cf = ev::getProperty(pkt.get(), "currentFrame");
    Value ih = ev::getProperty(pkt.get(), "initialHash");
    if (!ev::isNumber(cf) || !ev::isString(ih)) {
        return ev::throwTypeError("applyJoinDelta: packet requires numeric currentFrame and string initialHash");
    }
    const uint32_t joinFrame = static_cast<uint32_t>(std::max(0.0, ev::toDouble(cf)));
    const std::string joinInitial = ev::toUtf8(ih);
    std::map<uint32_t, FrameRecord> joinFrames;
    Value fArr = ev::getProperty(pkt.get(), "frames");
    if (ev::isArray(fArr)) {
        const uint32_t n = jsArrayLen(fArr);
        for (uint32_t i = 0; i < n; ++i) {
            ev::Persistent fo(ev::getElement(fArr, i));
            Value fv = ev::getProperty(fo.get(), "frame");
            Value hv = ev::getProperty(fo.get(), "hash");
            if (!ev::isNumber(fv) || !ev::isString(hv)) {
                return ev::throwTypeError("applyJoinDelta: each frame requires numeric frame and string hash");
            }
            FrameRecord rec;
            rec.frame = static_cast<uint32_t>(ev::toDouble(fv));
            rec.commitHash = ev::toUtf8(hv);
            Value inV = ev::getProperty(fo.get(), "inputs");
            rec.inputs.assign(rb->playerCount, 0);
            rec.confirmed.assign(rb->playerCount, 1);
            if (ev::isArray(inV)) {
                const uint32_t m = std::min<uint32_t>(rb->playerCount, jsArrayLen(inV));
                for (uint32_t p = 0; p < m; ++p) {
                    rec.inputs[p] = static_cast<int32_t>(ev::toDouble(ev::getElement(inV, p)));
                }
            }
            Value confV = ev::getProperty(fo.get(), "confirmed");
            if (ev::isArray(confV)) {
                const uint32_t m = std::min<uint32_t>(rb->playerCount, jsArrayLen(confV));
                for (uint32_t p = 0; p < m; ++p) rec.confirmed[p] = ev::toBool(ev::getElement(confV, p)) ? 1 : 0;
            }
            joinFrames[rec.frame] = std::move(rec);
        }
    }
    std::string joinHead = joinInitial;
    if (joinFrame > 0) {
        auto jit = joinFrames.find(joinFrame);
        if (jit == joinFrames.end()) return ev::throwError("applyJoinDelta: packet has no record for its currentFrame");
        joinHead = jit->second.commitHash;
    }
    if (joinHead.empty()) return ev::throwError("applyJoinDelta: packet has no commit hash for its currentFrame");

    Value deltaBytes = ev::getProperty(pkt.get(), "delta");
    Value applyFn = ev::getProperty(rb->timelineJs.get(), "applyDelta");
    auto r = ev::call(applyFn, rb->timelineJs.get(), std::span<const Value>(&deltaBytes, 1));
    if (r.thrown) return ev::throwValue(r.value);
    ev::Persistent deltaInfo(r.value);

    // Adopt the host's frame explicitly: applyDelta only fast-forwards, and a joiner's
    // own frames may have diverged from the host's.
    uint32_t restoredTracks = 0;
    bool threw = false;
    Value exc = ev::undefined();
    std::string err;
    if (!doRestore(*tl, joinHead, restoredTracks, threw, exc, err)) {
        return threw ? ev::throwValue(exc) : ev::throwError(err);
    }
    tl->branches[tl->currentBranch] = joinHead;
    tl->persistBranchPointer(tl->currentBranch, joinHead);

    // The real inputs this session has. The host may only have predicted some of them when it
    // made the packet, and nobody will send them here again.
    struct KnownInput {
        uint32_t frame, player;
        int32_t input;
    };
    std::vector<KnownInput> known;
    for (const auto& [f, rec] : rb->frames) {
        const auto jit = joinFrames.find(f);
        if (jit == joinFrames.end() && f <= joinFrame) continue;
        for (uint32_t p = 0; p < rb->playerCount && p < rec.confirmed.size(); ++p) {
            if (rec.confirmed[p] && (jit == joinFrames.end() || !jit->second.confirmed[p])) known.push_back({f, p, rec.inputs[p]});
        }
    }

    // Hydrate frame table & metadata
    rb->currentFrame = joinFrame;
    rb->initialHash = joinInitial;
    rb->frames = std::move(joinFrames);
    // Frames before the packet's window count as confirmed; the host's own
    // unconfirmed frames keep the watermark below them.
    rb->confirmedThrough = rb->frames.empty() ? joinFrame : rb->frames.begin()->first - 1;
    checkConfirmedPeerHashes(*rb);
    rb->lastConfirmedFrame.assign(rb->playerCount, 0);
    if (auto lit = rb->frames.find(joinFrame); lit != rb->frames.end()) rb->lastConfirmedInput = lit->second.inputs;
    for (const auto& [f, rec] : rb->frames) {
        for (uint32_t p = 0; p < rb->playerCount; ++p) {
            if (rec.confirmed[p]) rb->noteConfirmed(p, f, rec.inputs[p]);
        }
    }
    rb->hashCheckStalled = false;
    rb->desyncDetected = false;
    for (const KnownInput& k : known) {
        const Value argv[3] = {ev::fromDouble(static_cast<double>(k.frame)), ev::fromDouble(static_cast<double>(k.player)),
                               ev::fromDouble(static_cast<double>(k.input))};
        auto fed = ev::catchThrow([&] { return js_rbReceiveRemoteInput(selfP.get(), argv); });
        if (fed.thrown) return ev::throwValue(fed.value);
    }

    ObjectBuilder out;
    out.set("currentFrame", ev::fromDouble(static_cast<double>(rb->currentFrame)));
    out.set("headHash", ev::fromUtf8(tl->headHash));
    out.set("restoredTracks", ev::fromDouble(static_cast<double>(restoredTracks)));
    out.set("deltaInfo", deltaInfo.get());
    return out.get();
}

Value js_rbReconcileBranch(Value self, std::span<const Value> a) {
    auto* rb = unwrapRb(self, "TimelineRollbackSession.reconcileBranch");
    if (!rb) return ev::undefined();
    Value mergeFn = ev::getProperty(rb->timelineJs.get(), "merge");
    auto r = ev::call(mergeFn, rb->timelineJs.get(), a);
    if (r.thrown) return ev::throwValue(r.value);
    // Keep current frame's commit hash updated to merged head if merge succeeded
    if (HostTimeline* tl = rb->timeline(); tl && rb->frames.count(rb->currentFrame)) {
        rb->frames[rb->currentFrame].commitHash = tl->headHash;
    }
    return r.value;
}

Value js_rbStats(Value self, std::span<const Value>) {
    auto* rb = unwrapRb(self, "TimelineRollbackSession.stats");
    if (!rb) return ev::undefined();
    HostTimeline* tl = rb->timeline();
    ObjectBuilder out;
    out.set("currentFrame", ev::fromDouble(static_cast<double>(rb->currentFrame)));
    out.set("rollbackCount", ev::fromDouble(static_cast<double>(rb->rollbackCount)));
    out.set("totalFramesResimulated", ev::fromDouble(static_cast<double>(rb->totalFramesResimulated)));
    out.set("desyncDetected", ev::fromBool(rb->desyncDetected));
    out.set("bufferedFrames", ev::fromDouble(static_cast<double>(rb->frames.size())));
    out.set("confirmedThrough", ev::fromDouble(static_cast<double>(rb->confirmedThrough)));
    out.set("hashCheckStalled", ev::fromBool(rb->hashCheckStalled));
    out.set("dedupHits", ev::fromDouble(tl ? static_cast<double>(tl->dedupHits) : 0.0));
    out.set("uniqueBlobs", ev::fromDouble(tl ? static_cast<double>(tl->blobs.size()) : 0.0));
    return out.get();
}

}  // namespace

Value createTimelineRollbackSessionImpl(Value timelineVal, Value tickFn, Value optsVal) {
    HostTimeline* tl = unwrapTimeline(timelineVal, "createRollbackSession");
    if (!tl) return ev::undefined();
    if (!ev::isFunction(tickFn)) {
        return ev::throwTypeError("createRollbackSession: tickFn(inputs, frame) function required");
    }

    auto st = std::make_unique<TimelineRollbackState>();
    st->timelineJs.set(timelineVal);
    st->tickFn.set(tickFn);
    if (ev::isObject(optsVal)) {
        ev::Persistent o(optsVal);
        Value pc = ev::getProperty(o.get(), "playerCount");
        if (ev::isNumber(pc)) st->playerCount = std::clamp<uint32_t>(static_cast<uint32_t>(ev::toDouble(pc)), 1u, 16u);
        Value lp = ev::getProperty(o.get(), "localPlayerId");
        if (ev::isNumber(lp)) st->localPlayerId = std::min<uint32_t>(static_cast<uint32_t>(ev::toDouble(lp)), st->playerCount - 1);
        Value mr = ev::getProperty(o.get(), "maxRollbackFrames");
        if (ev::isNumber(mr)) st->maxRollbackFrames = std::clamp<uint32_t>(static_cast<uint32_t>(ev::toDouble(mr)), 4u, 2048u);
    }
    st->lastConfirmedInput.assign(st->playerCount, 0);
    st->lastConfirmedFrame.assign(st->playerCount, 0);

    // Ensure frame 0 checkpoint exists in the backing BLAKE3 timeline
    if (tl->headHash.empty()) {
        std::string h0;
        bool threw = false;
        Value exc = ev::undefined();
        std::string err;
        if (!doCheckpoint(*tl, "frame:0", h0, threw, exc, err, 0)) {
            return threw ? ev::throwValue(exc) : ev::throwError(err);
        }
        st->initialHash = h0;
    } else {
        st->initialHash = tl->headHash;
    }

    ev::Persistent inst(g_tlRollbackClass.createInstance(std::move(st)));
    ev::setProperty(inst.get(), "timeline", timelineVal);
    return inst.get();
}

namespace {

Value js_tlCreateRollbackSession(Value self, std::span<const Value> a) {
    if (a.empty()) return ev::throwTypeError("Timeline.createRollbackSession(tickFn, opts?)");
    return createTimelineRollbackSessionImpl(self, a[0], a.size() >= 2 ? a[1] : ev::undefined());
}

}  // namespace

void decorateTimelineRollbackMethods(ObjectBuilder& proto) {
    g_tlRollbackClass.install("TimelineRollbackSession", 0, nullptr, [](ev::ObjectBuilder& b) {
        b.def("advanceFrame", 1, &js_rbAdvanceFrame);
        b.def("receiveRemoteInput", 4, &js_rbReceiveRemoteInput);
        b.def("frameHash", 1, &js_rbFrameHash);
        b.def("bisectDesync", 1, &js_rbBisectDesync);
        b.def("exportJoinDelta", 1, &js_rbExportJoinDelta);
        b.def("applyJoinDelta", 1, &js_rbApplyJoinDelta);
        b.def("reconcileBranch", 2, &js_rbReconcileBranch);
        b.def("stats", 0, &js_rbStats);
    }, /*global=*/false);
    proto.def("createRollbackSession", 2, &js_tlCreateRollbackSession);
}

}  // namespace bro::bronze_host::timeline_detail
