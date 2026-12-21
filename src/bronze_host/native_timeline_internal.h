#pragma once

// Internal declarations for bro.timeline (split into codecs + Merkle DAG/JS API).

#include "bronze_host/host_builder.h"
#include "bronze_host/native_dynamics_internal.h"
#include "bronze_host/native_scene_internal.h"

#include <brocas/cas.h>

#include <cstdint>
#include <cstring>
#include <map>
#include <memory>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace bro::bronze_host::timeline_detail {

namespace ev = bronze::embed;
using Value = bronze::Value;

// ---------------------------------------------------------------------------
// Bounds-checked little-endian binary helpers
// ---------------------------------------------------------------------------

struct BinWriter {
    std::vector<uint8_t> buf;

    void u8(uint8_t v) { buf.push_back(v); }
    void u16(uint16_t v) {
        buf.push_back(static_cast<uint8_t>(v & 0xFF));
        buf.push_back(static_cast<uint8_t>((v >> 8) & 0xFF));
    }
    void u32(uint32_t v) {
        for (int i = 0; i < 4; ++i) buf.push_back(static_cast<uint8_t>((v >> (i * 8)) & 0xFF));
    }
    void u64(uint64_t v) {
        for (int i = 0; i < 8; ++i) buf.push_back(static_cast<uint8_t>((v >> (i * 8)) & 0xFF));
    }
    void f32(float v) {
        uint32_t bits = 0;
        std::memcpy(&bits, &v, 4);
        u32(bits);
    }
    void f64(double v) {
        uint64_t bits = 0;
        std::memcpy(&bits, &v, 8);
        u64(bits);
    }
    void bytes(const void* p, size_t n) {
        if (n == 0) return;
        const auto* src = static_cast<const uint8_t*>(p);
        buf.insert(buf.end(), src, src + n);
    }
    void str32(const std::string& s) {
        u32(static_cast<uint32_t>(s.size()));
        bytes(s.data(), s.size());
    }
};

struct BinReader {
    const uint8_t* data = nullptr;
    size_t size = 0;
    size_t pos = 0;

    bool avail(size_t n) const { return pos <= size && n <= (size - pos); }
    bool u8(uint8_t& out) {
        if (!avail(1)) return false;
        out = data[pos++];
        return true;
    }
    bool u16(uint16_t& out) {
        if (!avail(2)) return false;
        out = static_cast<uint16_t>(data[pos]) | (static_cast<uint16_t>(data[pos + 1]) << 8);
        pos += 2;
        return true;
    }
    bool u32(uint32_t& out) {
        if (!avail(4)) return false;
        out = 0;
        for (int i = 0; i < 4; ++i) out |= (static_cast<uint32_t>(data[pos + i]) << (i * 8));
        pos += 4;
        return true;
    }
    bool u64(uint64_t& out) {
        if (!avail(8)) return false;
        out = 0;
        for (int i = 0; i < 8; ++i) out |= (static_cast<uint64_t>(data[pos + i]) << (i * 8));
        pos += 8;
        return true;
    }
    bool f32(float& out) {
        uint32_t bits = 0;
        if (!u32(bits)) return false;
        std::memcpy(&out, &bits, 4);
        return true;
    }
    bool f64(double& out) {
        uint64_t bits = 0;
        if (!u64(bits)) return false;
        std::memcpy(&out, &bits, 8);
        return true;
    }
    bool fixed(void* dst, size_t n) {
        if (!avail(n)) return false;
        if (n > 0) std::memcpy(dst, data + pos, n);
        pos += n;
        return true;
    }
    bool str32(std::string& out) {
        uint32_t n = 0;
        if (!u32(n) || !avail(n)) return false;
        out.assign(reinterpret_cast<const char*>(data + pos), n);
        pos += n;
        return true;
    }
};

inline uint32_t jsArrayLen(Value arr) {
    if (!ev::isObject(arr)) return 0;
    Value lenV = ev::getProperty(arr, "length");
    if (!ev::isNumber(lenV)) return 0;
    double d = ev::toDouble(lenV);
    return (d > 0.0) ? static_cast<uint32_t>(d) : 0u;
}

inline std::string blake3Hex(const void* data, size_t len) {
    return bro::cas::Hasher::hash(data, len).to_hex();
}

Value makeUint8Array(const std::vector<uint8_t>& bytes);

// ---------------------------------------------------------------------------
// Track records & Merkle DAG state
// ---------------------------------------------------------------------------

enum class TrackKind { Dynamics, Scene, Table, State, Dom, Entities };

inline const char* trackKindStr(TrackKind k) {
    switch (k) {
        case TrackKind::Dynamics: return "dynamics";
        case TrackKind::Scene:    return "scene";
        case TrackKind::Table:    return "table";
        case TrackKind::State:    return "state";
        case TrackKind::Dom:      return "dom";
        case TrackKind::Entities: return "entities";
    }
    return "state";
}

struct TrackRecord {
    std::string name;
    TrackKind kind = TrackKind::State;
    int32_t worldId = -1;
    std::vector<uint32_t> bodyIds;
    bool fullWorldSnapshot = true;
    std::weak_ptr<scene::SceneGraph::LivenessToken> sceneToken;
    std::vector<uint32_t> sceneNodeIds;
    std::unique_ptr<ev::Persistent> tableJs;
    std::unique_ptr<ev::Persistent> getterFn;
    std::unique_ptr<ev::Persistent> setterFn;
    // DOM root element handle
    std::unique_ptr<ev::Persistent> domRootJs;
    // Dynamic entity lifecycle hooks: { list, serialize, spawn, destroy, restore }
    std::unique_ptr<ev::Persistent> entHooksJs;
};

struct ManifestEntry {
    std::string kind;
    std::string blobHash;
    uint64_t byteSize = 0;
};

struct CommitNode {
    std::string hash;
    std::string parent;
    // Second parent of a merge commit (the merged-in "theirs"); empty otherwise.
    std::string mergeParent;
    std::string label;
    uint64_t seq = 0;
    uint64_t timestampMs = 0;
    std::map<std::string, ManifestEntry> entries;

    template <class F>
    void forEachParent(F&& f) const {
        if (!parent.empty()) f(parent);
        if (!mergeParent.empty()) f(mergeParent);
    }
};

struct HostTimeline {
    std::vector<TrackRecord> tracks;
    std::unordered_map<std::string, std::vector<uint8_t>> blobs;
    std::unordered_map<std::string, CommitNode> commits;
    std::map<std::string, std::string> branches;
    std::string currentBranch = "main";
    std::string headHash;
    uint64_t nextSeq = 1;
    uint64_t dedupHits = 0;
    std::unique_ptr<bro::cas::Store> casStore;
    std::unordered_map<std::string, bro::cas::Hash256> commitChunkByCommitHash;

    HostTimeline();
    std::string putBlob(std::vector<uint8_t>&& data);
    const std::vector<uint8_t>* getBlob(const std::string& h);
    void persistCommitAndBranch(const CommitNode& c);
    void persistBranchPointer(const std::string& bname, const std::string& chash);
    void loadFromCasStore();
    TrackRecord* findTrack(const std::string& name);
    bool resolveRef(const std::string& ref, std::string& outHash, std::string* outBranch = nullptr) const;
};

// Shared DAG helpers (native_timeline.cpp)
uint64_t nowMs();
std::string computeCommitHash(const CommitNode& c);
std::vector<uint8_t> serializeCommitNode(const CommitNode& c);
bool deserializeCommitNode(const std::vector<uint8_t>& raw, CommitNode& c);
HostTimeline* unwrapTimeline(Value v, const char* fnName);
bool doCheckpoint(HostTimeline& tl, const std::string& label, std::string& outHash,
                  bool& threw, Value& exc, std::string& err, uint64_t overrideSeq = UINT64_MAX);
bool doRestore(HostTimeline& tl, const std::string& targetHash, uint32_t& restoredCount,
               bool& threw, Value& exc, std::string& err);

// True when `anc` is `desc` or reachable from it through parent / mergeParent links.
// `lookup(hash)` returns the commit or nullptr (lets callers include staged commits).
template <class Lookup>
bool isAncestorOf(const std::string& anc, const std::string& desc, Lookup&& lookup) {
    if (anc.empty() || desc.empty()) return false;
    std::vector<std::string> stack{desc};
    std::unordered_set<std::string> seen;
    while (!stack.empty()) {
        std::string cur = std::move(stack.back());
        stack.pop_back();
        if (cur == anc) return true;
        if (!seen.insert(cur).second) continue;
        if (const CommitNode* c = lookup(cur)) {
            c->forEachParent([&](const std::string& p) { stack.push_back(p); });
        }
    }
    return false;
}

// Branch exploration, 3-way merge, and wire delta sync methods (native_timeline_sync.cpp)
void decorateTimelineSyncMethods(ObjectBuilder& proto);

// Content-addressed rollback networking session (native_timeline_rollback.cpp)
Value createTimelineRollbackSessionImpl(Value timelineVal, Value tickFn, Value optsVal);
void decorateTimelineRollbackMethods(ObjectBuilder& proto);

// Real bro.net / transport-wired rollback netcode (native_timeline_net.cpp)
void decorateTimelineNetRollbackMethods(ObjectBuilder& proto);

// Live subsystem encode / restore / structural diff codecs (native_timeline_codecs.cpp)
bool encodeTrack(const TrackRecord& tr, std::vector<uint8_t>& out, bool& threw, Value& exc, std::string& err);
bool restoreTrack(const TrackRecord& tr, const std::vector<uint8_t>& bytes, bool& threw, Value& exc, std::string& err);
void populateTrackDiff(const std::string& kind, const std::vector<uint8_t>& bytesA,
                       const std::vector<uint8_t>& bytesB, ObjectBuilder& entry);

}  // namespace bro::bronze_host::timeline_detail
