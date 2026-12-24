// bro.timeline — Content-addressed, forkable, time-travel live world & app engine.
// Merkle DAG, branching, counterfactual exploration, and tamper-checked delta sync.

#include "util/log.h"
#include "bronze_host/host_access.h"
#include "bronze_host/host_bro_namespaces.h"
#include "bronze_host/host_class.h"
#include "bronze_host/native_timeline_internal.h"
#include "embed/embed_unread_options.h"
#include "util/asset_path.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <set>
#include <unordered_set>

namespace bro::bronze_host {

namespace timeline_detail {

uint64_t nowMs() {
    using namespace std::chrono;
    return static_cast<uint64_t>(duration_cast<milliseconds>(system_clock::now().time_since_epoch()).count());
}

std::string computeCommitHash(const CommitNode& c) {
    BinWriter bw;
    bw.bytes("BCMT", 4);
    bw.u32(1);
    bw.str32(c.parent);
    bw.str32(c.label);
    bw.u64(c.seq);
    bw.u32(static_cast<uint32_t>(c.entries.size()));
    for (const auto& [name, e] : c.entries) {
        bw.str32(name);
        bw.str32(e.kind);
        bw.str32(e.blobHash);
        bw.u64(e.byteSize);
    }
    // Only merge commits hash a second parent, so every other commit keeps its hash.
    if (!c.mergeParent.empty()) {
        bw.bytes("MRGP", 4);
        bw.str32(c.mergeParent);
    }
    return blake3Hex(bw.buf.data(), bw.buf.size());
}

// Record layout: "BCMN", version, hash, parent, [version 2: mergeParent], seq,
// timestampMs, label, entries. Commits without a second parent are written as
// version 1, byte-identical to records from before merge parents existed.
std::vector<uint8_t> serializeCommitNode(const CommitNode& c) {
    BinWriter bw;
    bw.bytes("BCMN", 4);
    const bool merge = !c.mergeParent.empty();
    bw.u32(merge ? 2 : 1);
    bw.str32(c.hash);
    bw.str32(c.parent);
    if (merge) bw.str32(c.mergeParent);
    bw.u64(c.seq);
    bw.u64(c.timestampMs);
    bw.str32(c.label);
    bw.u32(static_cast<uint32_t>(c.entries.size()));
    for (const auto& [name, e] : c.entries) {
        bw.str32(name);
        bw.str32(e.kind);
        bw.str32(e.blobHash);
        bw.u64(e.byteSize);
    }
    return bw.buf;
}

bool deserializeCommitNode(const std::vector<uint8_t>& raw, CommitNode& c) {
    BinReader br{raw.data(), raw.size(), 0};
    char magic[4] = {};
    uint32_t ver = 0, entryCount = 0;
    if (!br.fixed(magic, 4) || std::memcmp(magic, "BCMN", 4) != 0 || !br.u32(ver) || (ver != 1 && ver != 2)) {
        return false;
    }
    c.mergeParent.clear();
    if (!br.str32(c.hash) || !br.str32(c.parent)) return false;
    if (ver == 2 && (!br.str32(c.mergeParent) || c.mergeParent.empty())) return false;
    if (!br.u64(c.seq) || !br.u64(c.timestampMs) ||
        !br.str32(c.label) || !br.u32(entryCount)) return false;
    c.entries.clear();
    for (uint32_t i = 0; i < entryCount; ++i) {
        std::string name;
        ManifestEntry e;
        if (!br.str32(name) || !br.str32(e.kind) || !br.str32(e.blobHash) || !br.u64(e.byteSize)) return false;
        c.entries.emplace(std::move(name), std::move(e));
    }
    return computeCommitHash(c) == c.hash;
}

HostTimeline::HostTimeline() { branches["main"] = ""; }

std::string HostTimeline::putBlob(std::vector<uint8_t>&& data) {
    std::string h = blake3Hex(data.data(), data.size());
    if (blobs.count(h)) {
        ++dedupHits;
        return h;
    }
    if (casStore) {
        auto ch = bro::cas::Hash256::from_hex(h);
        if (ch && casStore->has_chunk(*ch)) ++dedupHits;
        else casStore->put_chunk(data.data(), data.size());
    }
    blobs.emplace(h, std::move(data));
    return h;
}

const std::vector<uint8_t>* HostTimeline::getBlob(const std::string& h) {
    auto it = blobs.find(h);
    if (it != blobs.end()) return &it->second;
    if (casStore) {
        if (auto ch = bro::cas::Hash256::from_hex(h)) {
            if (auto data = casStore->read_chunk(*ch)) {
                auto [ins, _] = blobs.emplace(h, std::move(*data));
                return &ins->second;
            }
        }
    }
    return nullptr;
}

void HostTimeline::persistCommitAndBranch(const CommitNode& c) {
    if (!casStore) return;
    std::vector<uint8_t> raw = serializeCommitNode(c);
    bro::cas::Hash256 chunkHash = casStore->put_chunk(raw.data(), raw.size());
    commitChunkByCommitHash[c.hash] = chunkHash;
    const bool saved = casStore->register_root("commit:" + c.hash, chunkHash) &&
                       casStore->register_root("branch:" + currentBranch, chunkHash) &&
                       casStore->register_root("head", chunkHash);
    if (!saved) LOG_ERROR("bro.timeline: commit %s could not be saved to its store", c.hash.c_str());
}

void HostTimeline::persistBranchPointer(const std::string& bname, const std::string& chash) {
    if (!casStore || chash.empty()) return;
    auto it = commitChunkByCommitHash.find(chash);
    if (it != commitChunkByCommitHash.end()) {
        casStore->register_root("branch:" + bname, it->second);
    }
}

void HostTimeline::loadFromCasStore() {
    if (!casStore) return;
    auto roots = casStore->list_roots();
    auto loadCommitByChunk = [&](const bro::cas::Hash256& ch, std::string& outHash) -> bool {
        auto raw = casStore->read_chunk(ch);
        if (!raw) return false;
        CommitNode c;
        if (!deserializeCommitNode(*raw, c)) return false;
        outHash = c.hash;
        if (c.seq >= nextSeq) nextSeq = c.seq + 1;
        commitChunkByCommitHash[c.hash] = ch;
        commits[c.hash] = std::move(c);
        return true;
    };
    for (const auto& [rname, rhash] : roots) {
        std::string ch;
        if (rname.rfind("commit:", 0) == 0) {
            loadCommitByChunk(rhash, ch);
        } else if (rname.rfind("branch:", 0) == 0) {
            if (loadCommitByChunk(rhash, ch)) branches[rname.substr(7)] = ch;
        } else if (rname == "head") {
            if (loadCommitByChunk(rhash, ch)) headHash = ch;
        }
    }
}

TrackRecord* HostTimeline::findTrack(const std::string& name) {
    for (auto& t : tracks) if (t.name == name) return &t;
    return nullptr;
}

bool HostTimeline::resolveRef(const std::string& ref, std::string& outHash, std::string* outBranch) const {
    if (ref.empty()) {
        if (headHash.empty()) return false;
        outHash = headHash;
        return true;
    }
    auto bit = branches.find(ref);
    if (bit != branches.end() && !bit->second.empty()) {
        outHash = bit->second;
        if (outBranch) *outBranch = ref;
        return true;
    }
    if (commits.count(ref)) {
        outHash = ref;
        return true;
    }
    std::string match;
    for (const auto& [h, _] : commits) {
        if (h.rfind(ref, 0) == 0) {
            if (!match.empty()) return false;
            match = h;
        }
    }
    if (!match.empty()) { outHash = match; return true; }
    return false;
}

HostClass g_timelineClass;

HostTimeline* unwrapTimeline(Value v, const char* fnName) {
    if (!ev::isObject(v)) {
        ev::throwTypeError(std::string(fnName) + ": invalid Timeline handle");
        return nullptr;
    }
    auto* tl = static_cast<HostTimeline*>(g_timelineClass.unwrap(v));
    if (!tl) ev::throwTypeError(std::string(fnName) + ": invalid Timeline handle");
    return tl;
}

bool doCheckpoint(HostTimeline& tl, const std::string& label, std::string& outHash,
                  bool& threw, Value& exc, std::string& err, uint64_t overrideSeq) {
    threw = false;
    CommitNode node;
    node.parent = tl.headHash;
    node.label = label;
    if (overrideSeq != UINT64_MAX) {
        node.seq = overrideSeq;
        if (tl.nextSeq <= overrideSeq) tl.nextSeq = overrideSeq + 1;
    } else {
        node.seq = tl.nextSeq++;
    }
    node.timestampMs = nowMs();

    for (const auto& tr : tl.tracks) {
        std::vector<uint8_t> raw;
        if (!encodeTrack(tr, raw, threw, exc, err)) return false;
        const uint64_t sz = raw.size();
        std::string bh = tl.putBlob(std::move(raw));
        node.entries[tr.name] = ManifestEntry{trackKindStr(tr.kind), std::move(bh), sz};
    }

    node.hash = computeCommitHash(node);
    outHash = node.hash;
    tl.persistCommitAndBranch(node);
    tl.commits[node.hash] = std::move(node);
    tl.headHash = outHash;
    tl.branches[tl.currentBranch] = outHash;
    return true;
}

bool doRestore(HostTimeline& tl, const std::string& targetHash, uint32_t& restoredCount,
               bool& threw, Value& exc, std::string& err) {
    threw = false;
    restoredCount = 0;
    auto cit = tl.commits.find(targetHash);
    if (cit == tl.commits.end()) {
        err = "timeline.restore: unknown commit '" + targetHash + "'";
        return false;
    }
    const CommitNode& commit = cit->second;
    for (const auto& tr : tl.tracks) {
        auto eit = commit.entries.find(tr.name);
        if (eit == commit.entries.end()) continue;
        const auto* blob = tl.getBlob(eit->second.blobHash);
        if (!blob) {
            err = "timeline.restore: missing blob for track '" + tr.name + "'";
            return false;
        }
        if (!restoreTrack(tr, *blob, threw, exc, err)) return false;
        ++restoredCount;
    }
    tl.headHash = targetHash;
    return true;
}

}  // namespace timeline_detail

namespace {

using namespace timeline_detail;

// ---------------------------------------------------------------------------
// JS API methods
// ---------------------------------------------------------------------------

Value js_tl_trackDynamics(Value self, std::span<const Value> a) {
    HostTimeline* tl = unwrapTimeline(self, "Timeline.trackDynamics");
    if (!tl) return ev::undefined();
    if (a.size() < 3 || !ev::isString(a[0]) || !ev::isObject(a[1]) || !ev::isArray(a[2])) {
        return ev::throwTypeError("Timeline.trackDynamics(name, world, bodyIds): invalid arguments");
    }
    auto* hw = static_cast<dynamics_detail::HostDynamicsWorld*>(dynamics_detail::g_dynamicsWorldClass.unwrap(a[1]));
    if (!hw || !dynamics_detail::worldOf(hw->worldId)) {
        return ev::throwTypeError("Timeline.trackDynamics: invalid or destroyed dynamics world");
    }
    TrackRecord tr;
    tr.name = ev::toUtf8(a[0]);
    tr.kind = TrackKind::Dynamics;
    tr.worldId = hw->worldId;
    const uint32_t n = jsArrayLen(a[2]);
    tr.bodyIds.reserve(n);
    for (uint32_t i = 0; i < n; ++i) {
        Value v = ev::getElement(a[2], i);
        if (!ev::isNumber(v)) return ev::throwTypeError("Timeline.trackDynamics: bodyIds must be numbers");
        tr.bodyIds.push_back(dynamics_detail::rawId(static_cast<int32_t>(ev::toDouble(v))));
    }
    if (a.size() >= 4 && ev::isObject(a[3])) {
        ev::Persistent opts(a[3]);
        Value fw = ev::getProperty(opts.get(), "fullWorld");
        if (ev::isBool(fw)) tr.fullWorldSnapshot = ev::toBool(fw);
    }
    if (auto* ex = tl->findTrack(tr.name)) *ex = std::move(tr);
    else tl->tracks.push_back(std::move(tr));
    return self;
}

Value js_tl_trackScene(Value self, std::span<const Value> a) {
    HostTimeline* tl = unwrapTimeline(self, "Timeline.trackScene");
    if (!tl) return ev::undefined();
    if (a.size() < 2 || !ev::isString(a[0]) || !ev::isObject(a[1])) {
        return ev::throwTypeError("Timeline.trackScene(name, scene, nodes?): invalid arguments");
    }
    auto* gc = unwrapSceneGraphCell(a[1]);
    if (!gc || !gc->graph()) return ev::throwTypeError("Timeline.trackScene: invalid or destroyed SceneGraph");
    TrackRecord tr;
    tr.name = ev::toUtf8(a[0]);
    tr.kind = TrackKind::Scene;
    tr.sceneToken = gc->token;
    if (a.size() >= 3 && ev::isArray(a[2])) {
        const uint32_t n = jsArrayLen(a[2]);
        for (uint32_t i = 0; i < n; ++i) {
            Value v = ev::getElement(a[2], i);
            if (auto* node = unwrapSceneNode(v)) tr.sceneNodeIds.push_back(node->id());
            else if (ev::isString(v)) {
                if (auto* node = gc->graph()->findByName(ev::toUtf8(v))) tr.sceneNodeIds.push_back(node->id());
            }
        }
    }
    if (auto* ex = tl->findTrack(tr.name)) *ex = std::move(tr);
    else tl->tracks.push_back(std::move(tr));
    return self;
}

Value js_tl_trackTable(Value self, std::span<const Value> a) {
    HostTimeline* tl = unwrapTimeline(self, "Timeline.trackTable");
    if (!tl) return ev::undefined();
    if (a.size() < 2 || !ev::isString(a[0]) || !ev::isObject(a[1])) {
        return ev::throwTypeError("Timeline.trackTable(name, table): invalid arguments");
    }
    if (!ev::isFunction(ev::getProperty(a[1], "toBytes"))) {
        return ev::throwTypeError("Timeline.trackTable: argument is not a bro.table");
    }
    TrackRecord tr;
    tr.name = ev::toUtf8(a[0]);
    tr.kind = TrackKind::Table;
    tr.tableJs = std::make_unique<ev::Persistent>(a[1]);
    if (auto* ex = tl->findTrack(tr.name)) *ex = std::move(tr);
    else tl->tracks.push_back(std::move(tr));
    return self;
}

Value js_tl_trackState(Value self, std::span<const Value> a) {
    HostTimeline* tl = unwrapTimeline(self, "Timeline.trackState");
    if (!tl) return ev::undefined();
    if (a.size() < 3 || !ev::isString(a[0]) || !ev::isFunction(a[1]) || !ev::isFunction(a[2])) {
        return ev::throwTypeError("Timeline.trackState(name, getterFn, setterFn): invalid arguments");
    }
    TrackRecord tr;
    tr.name = ev::toUtf8(a[0]);
    tr.kind = TrackKind::State;
    tr.getterFn = std::make_unique<ev::Persistent>(a[1]);
    tr.setterFn = std::make_unique<ev::Persistent>(a[2]);
    if (auto* ex = tl->findTrack(tr.name)) *ex = std::move(tr);
    else tl->tracks.push_back(std::move(tr));
    return self;
}

Value js_tl_trackDom(Value self, std::span<const Value> a) {
    HostTimeline* tl = unwrapTimeline(self, "Timeline.trackDom");
    if (!tl) return ev::undefined();
    if (a.size() < 2 || !ev::isString(a[0]) || !ev::isObject(a[1])) {
        return ev::throwTypeError("Timeline.trackDom(name, rootElement): invalid arguments");
    }
    TrackRecord tr;
    tr.name = ev::toUtf8(a[0]);
    tr.kind = TrackKind::Dom;
    tr.domRootJs = std::make_unique<ev::Persistent>(a[1]);
    if (auto* ex = tl->findTrack(tr.name)) *ex = std::move(tr);
    else tl->tracks.push_back(std::move(tr));
    return self;
}

Value js_tl_trackEntities(Value self, std::span<const Value> a) {
    HostTimeline* tl = unwrapTimeline(self, "Timeline.trackEntities");
    if (!tl) return ev::undefined();
    if (a.size() < 2 || !ev::isString(a[0]) || !ev::isObject(a[1])) {
        return ev::throwTypeError("Timeline.trackEntities(name, { list, serialize, spawn, destroy, restore? }): invalid arguments");
    }
    if (!ev::isFunction(ev::getProperty(a[1], "list")) ||
        !ev::isFunction(ev::getProperty(a[1], "serialize")) ||
        !ev::isFunction(ev::getProperty(a[1], "spawn")) ||
        !ev::isFunction(ev::getProperty(a[1], "destroy"))) {
        return ev::throwTypeError("Timeline.trackEntities: hooks require list, serialize, spawn, and destroy functions");
    }
    TrackRecord tr;
    tr.name = ev::toUtf8(a[0]);
    tr.kind = TrackKind::Entities;
    tr.entHooksJs = std::make_unique<ev::Persistent>(a[1]);
    ev::noteOptionsTaken(a[1]);  // read again at each restore
    if (auto* ex = tl->findTrack(tr.name)) *ex = std::move(tr);
    else tl->tracks.push_back(std::move(tr));
    return self;
}

Value js_tl_checkpoint(Value self, std::span<const Value> a) {
    HostTimeline* tl = unwrapTimeline(self, "Timeline.checkpoint");
    if (!tl) return ev::undefined();
    std::string label = (!a.empty() && ev::isString(a[0])) ? ev::toUtf8(a[0]) : "";
    std::string hash, err;
    bool threw = false;
    Value exc = ev::undefined();
    if (!doCheckpoint(*tl, label, hash, threw, exc, err)) {
        return threw ? ev::throwValue(exc) : ev::throwError(err);
    }
    return ev::fromUtf8(hash);
}

Value js_tl_restore(Value self, std::span<const Value> a) {
    HostTimeline* tl = unwrapTimeline(self, "Timeline.restore");
    if (!tl) return ev::undefined();
    if (a.empty() || !ev::isString(a[0])) {
        return ev::throwTypeError("Timeline.restore(hashOrBranch): string required");
    }
    std::string targetHash, matchedBranch;
    if (!tl->resolveRef(ev::toUtf8(a[0]), targetHash, &matchedBranch)) {
        return ev::throwError("Timeline.restore: unknown commit or branch");
    }
    uint32_t restoredCount = 0;
    bool threw = false;
    Value exc = ev::undefined();
    std::string err;
    if (!doRestore(*tl, targetHash, restoredCount, threw, exc, err)) {
        return threw ? ev::throwValue(exc) : ev::throwError(err);
    }
    if (!matchedBranch.empty()) tl->currentBranch = matchedBranch;
    ObjectBuilder out;
    out.set("hash", ev::fromUtf8(targetHash));
    out.set("branch", ev::fromUtf8(tl->currentBranch));
    out.set("restoredTracks", ev::fromDouble(static_cast<double>(restoredCount)));
    return out.get();
}

Value js_tl_branch(Value self, std::span<const Value> a) {
    HostTimeline* tl = unwrapTimeline(self, "Timeline.branch");
    if (!tl) return ev::undefined();
    if (a.empty() || !ev::isString(a[0])) {
        return ev::throwTypeError("Timeline.branch(name, fromRef?): branch name required");
    }
    std::string name = ev::toUtf8(a[0]);
    std::string baseHash = tl->headHash;
    if (a.size() >= 2 && ev::isString(a[1])) {
        if (!tl->resolveRef(ev::toUtf8(a[1]), baseHash)) {
            return ev::throwError("Timeline.branch: unknown base ref");
        }
    }
    tl->branches[name] = baseHash;
    tl->persistBranchPointer(name, baseHash);
    return ev::fromUtf8(baseHash);
}

Value js_tl_checkout(Value self, std::span<const Value> a) {
    HostTimeline* tl = unwrapTimeline(self, "Timeline.checkout");
    if (!tl) return ev::undefined();
    if (a.empty() || !ev::isString(a[0])) {
        return ev::throwTypeError("Timeline.checkout(branchName): branch name required");
    }
    std::string name = ev::toUtf8(a[0]);
    auto it = tl->branches.find(name);
    if (it == tl->branches.end()) return ev::throwError("Timeline.checkout: unknown branch '" + name + "'");
    tl->currentBranch = name;
    uint32_t restoredCount = 0;
    if (!it->second.empty()) {
        bool threw = false;
        Value exc = ev::undefined();
        std::string err;
        if (!doRestore(*tl, it->second, restoredCount, threw, exc, err)) {
            return threw ? ev::throwValue(exc) : ev::throwError(err);
        }
    } else {
        tl->headHash.clear();
    }
    ObjectBuilder out;
    out.set("branch", ev::fromUtf8(name));
    out.set("hash", ev::fromUtf8(tl->headHash));
    out.set("restoredTracks", ev::fromDouble(static_cast<double>(restoredCount)));
    return out.get();
}

Value js_tl_branches(Value self, std::span<const Value>) {
    HostTimeline* tl = unwrapTimeline(self, "Timeline.branches");
    if (!tl) return ev::undefined();
    ObjectBuilder out;
    for (const auto& [name, h] : tl->branches) out.set(name, ev::fromUtf8(h));
    return out.get();
}

Value js_tl_head(Value self, std::span<const Value>) {
    HostTimeline* tl = unwrapTimeline(self, "Timeline.head");
    if (!tl) return ev::undefined();
    ObjectBuilder out;
    out.set("branch", ev::fromUtf8(tl->currentBranch));
    out.set("hash", ev::fromUtf8(tl->headHash));
    if (auto it = tl->commits.find(tl->headHash); it != tl->commits.end()) {
        out.set("seq", ev::fromDouble(static_cast<double>(it->second.seq)));
        out.set("label", ev::fromUtf8(it->second.label));
    } else {
        out.set("seq", ev::fromDouble(0.0));
        out.set("label", ev::fromUtf8(""));
    }
    return out.get();
}

Value js_tl_history(Value self, std::span<const Value> a) {
    HostTimeline* tl = unwrapTimeline(self, "Timeline.history");
    if (!tl) return ev::undefined();
    std::string ref = (!a.empty() && ev::isString(a[0])) ? ev::toUtf8(a[0]) : "";
    uint32_t limit = 1000;
    if (a.size() >= 2 && ev::isNumber(a[1])) {
        double d = ev::toDouble(a[1]);
        if (std::isfinite(d) && d > 0) limit = static_cast<uint32_t>(d);
    }
    std::string cur;
    if (!tl->resolveRef(ref, cur)) return ev::makeArray(0);
    ev::Persistent arr(ev::makeArray(0));
    uint32_t count = 0;
    std::unordered_set<std::string> visited;
    while (!cur.empty() && count < limit && !visited.count(cur)) {
        visited.insert(cur);
        auto it = tl->commits.find(cur);
        if (it == tl->commits.end()) break;
        const auto& c = it->second;
        ObjectBuilder row;
        row.set("hash", ev::fromUtf8(c.hash));
        row.set("parent", ev::fromUtf8(c.parent));
        if (!c.mergeParent.empty()) row.set("mergeParent", ev::fromUtf8(c.mergeParent));
        row.set("label", ev::fromUtf8(c.label));
        row.set("seq", ev::fromDouble(static_cast<double>(c.seq)));
        row.set("timestampMs", ev::fromDouble(static_cast<double>(c.timestampMs)));
        row.set("trackCount", ev::fromDouble(static_cast<double>(c.entries.size())));
        arr.set(ev::setElement(arr.get(), count++, row.get()));
        cur = c.parent;
    }
    return arr.get();
}

Value js_tl_stats(Value self, std::span<const Value>) {
    HostTimeline* tl = unwrapTimeline(self, "Timeline.stats");
    if (!tl) return ev::undefined();
    uint64_t totalBytes = 0;
    for (const auto& [_, b] : tl->blobs) totalBytes += b.size();
    ObjectBuilder out;
    out.set("commits", ev::fromDouble(static_cast<double>(tl->commits.size())));
    out.set("branches", ev::fromDouble(static_cast<double>(tl->branches.size())));
    out.set("uniqueBlobs", ev::fromDouble(static_cast<double>(tl->blobs.size())));
    out.set("totalBlobBytes", ev::fromDouble(static_cast<double>(totalBytes)));
    out.set("dedupHits", ev::fromDouble(static_cast<double>(tl->dedupHits)));
    out.set("trackCount", ev::fromDouble(static_cast<double>(tl->tracks.size())));
    out.set("persistent", ev::fromBool(tl->casStore != nullptr));
    return out.get();
}

Value js_tl_diff(Value self, std::span<const Value> a) {
    HostTimeline* tl = unwrapTimeline(self, "Timeline.diff");
    if (!tl) return ev::undefined();
    if (a.size() < 2 || !ev::isString(a[0]) || !ev::isString(a[1])) {
        return ev::throwTypeError("Timeline.diff(refA, refB, other): two commit/branch strings required");
    }
    // refB may be another timeline's: a peer's, whose frame is not the same.
    HostTimeline* tlB = tl;
    if (a.size() > 2 && !ev::isUndefined(a[2])) {
        tlB = unwrapTimeline(a[2], "Timeline.diff");
        if (!tlB) return ev::undefined();
    }
    std::string hashA, hashB;
    if (!tl->resolveRef(ev::toUtf8(a[0]), hashA) || !tlB->resolveRef(ev::toUtf8(a[1]), hashB)) {
        return ev::throwError("Timeline.diff: unknown commit or branch");
    }
    const CommitNode& cA = tl->commits.at(hashA);
    const CommitNode& cB = tlB->commits.at(hashB);

    std::set<std::string> names;
    for (const auto& [k, _] : cA.entries) names.insert(k);
    for (const auto& [k, _] : cB.entries) names.insert(k);

    bool allIdentical = true;
    ObjectBuilder tracksObj;
    for (const std::string& name : names) {
        auto itA = cA.entries.find(name);
        auto itB = cB.entries.find(name);
        const std::string hA = (itA != cA.entries.end()) ? itA->second.blobHash : "";
        const std::string hB = (itB != cB.entries.end()) ? itB->second.blobHash : "";
        const std::string kind = (itB != cB.entries.end()) ? itB->second.kind : itA->second.kind;
        const bool changed = (hA != hB);
        if (changed) allIdentical = false;

        ObjectBuilder entry;
        entry.set("kind", ev::fromUtf8(kind));
        entry.set("changed", ev::fromBool(changed));
        entry.set("hashA", ev::fromUtf8(hA));
        entry.set("hashB", ev::fromUtf8(hB));
        if (changed && !hA.empty() && !hB.empty()) {
            const auto* bA = tl->getBlob(hA);
            const auto* bB = tlB->getBlob(hB);
            if (bA && bB) populateTrackDiff(kind, *bA, *bB, entry);
        }
        tracksObj.set(name, entry.get());
    }

    ObjectBuilder out;
    out.set("hashA", ev::fromUtf8(hashA));
    out.set("hashB", ev::fromUtf8(hashB));
    out.set("identical", ev::fromBool(allIdentical));
    out.set("tracks", tracksObj.get());
    return out.get();
}

Value js_timeline_create(Value, std::span<const Value> a) {
    auto tl = std::make_unique<HostTimeline>();
    if (!a.empty() && ev::isObject(a[0])) {
        ev::Persistent o(a[0]);
        Value sp = ev::getProperty(o.get(), "storePath");
        if (ev::isString(sp)) {
            std::string raw = ev::toUtf8(sp);
            if (!raw.empty()) {
                std::string resolved = util::resolveAssetWritePath(raw);
                requirePathAccess(resolved, /*write=*/true);
                bro::cas::StoreOptions opts;
                Value vr = ev::getProperty(o.get(), "verifyOnRead");
                if (ev::isBool(vr)) opts.verify_on_read = ev::toBool(vr);
                try {
                    tl->casStore = std::make_unique<bro::cas::Store>(std::filesystem::path(resolved), opts);
                    tl->loadFromCasStore();
                } catch (const std::exception& e) {
                    return ev::throwError(std::string("bro.timeline.create: ") + e.what());
                }
            }
        }
    }
    return g_timelineClass.createInstance(std::move(tl));
}

void decorateTimeline(ObjectBuilder& proto) {
    proto.def("trackDynamics", 3, &js_tl_trackDynamics);
    proto.def("trackScene", 2, &js_tl_trackScene);
    proto.def("trackTable", 2, &js_tl_trackTable);
    proto.def("trackState", 3, &js_tl_trackState);
    proto.def("trackDom", 2, &js_tl_trackDom);
    proto.def("trackEntities", 2, &js_tl_trackEntities);
    proto.def("checkpoint", 1, &js_tl_checkpoint);
    proto.def("restore", 1, &js_tl_restore);
    proto.def("branch", 2, &js_tl_branch);
    proto.def("checkout", 1, &js_tl_checkout);
    proto.def("branches", 0, &js_tl_branches);
    proto.def("head", 0, &js_tl_head);
    proto.def("history", 2, &js_tl_history);
    proto.def("stats", 0, &js_tl_stats);
    proto.def("diff", 2, &js_tl_diff);
    decorateTimelineSyncMethods(proto);
    decorateTimelineMatchMethods(proto);
}

}  // namespace

Value makeBroTimelineValue() {
    g_timelineClass.install(
        "Timeline", 0,
        [](Value, std::span<const Value>) -> Value {
            return ev::throwTypeError("Timeline: use bro.timeline.create()");
        },
        decorateTimeline);
    ObjectBuilder o;
    o.set("available", ev::fromBool(true));
    o.def("create", 1, &js_timeline_create);
    o.set("Timeline", g_timelineClass.constructor());
    return o.get();
}

}  // namespace bro::bronze_host
