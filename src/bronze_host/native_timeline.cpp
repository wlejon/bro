// bro.timeline — Content-addressed, forkable, time-travel live world & app engine.
// Merkle DAG, branching, counterfactual exploration, and tamper-checked delta sync.

#include "bronze_host/host_bro_namespaces.h"
#include "bronze_host/host_class.h"
#include "bronze_host/native_timeline_internal.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>
#include <set>
#include <unordered_set>

namespace bro::bronze_host {

namespace {

using namespace timeline_detail;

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
    return blake3Hex(bw.buf.data(), bw.buf.size());
}

struct HostTimeline {
    std::vector<TrackRecord> tracks;
    std::unordered_map<std::string, std::vector<uint8_t>> blobs;
    std::unordered_map<std::string, CommitNode> commits;
    std::map<std::string, std::string> branches;
    std::string currentBranch = "main";
    std::string headHash;
    uint64_t nextSeq = 1;
    uint64_t dedupHits = 0;

    HostTimeline() { branches["main"] = ""; }

    std::string putBlob(std::vector<uint8_t>&& data) {
        std::string h = blake3Hex(data.data(), data.size());
        if (blobs.count(h)) {
            ++dedupHits;
            return h;
        }
        blobs.emplace(h, std::move(data));
        return h;
    }

    TrackRecord* findTrack(const std::string& name) {
        for (auto& t : tracks) if (t.name == name) return &t;
        return nullptr;
    }

    bool resolveRef(const std::string& ref, std::string& outHash, std::string* outBranch = nullptr) const {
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
};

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
                  bool& threw, Value& exc, std::string& err) {
    threw = false;
    CommitNode node;
    node.parent = tl.headHash;
    node.label = label;
    node.seq = tl.nextSeq++;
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
        auto bit = tl.blobs.find(eit->second.blobHash);
        if (bit == tl.blobs.end()) {
            err = "timeline.restore: missing blob for track '" + tr.name + "'";
            return false;
        }
        if (!restoreTrack(tr, bit->second, threw, exc, err)) return false;
        ++restoredCount;
    }
    tl.headHash = targetHash;
    return true;
}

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
    return out.get();
}

Value js_tl_diff(Value self, std::span<const Value> a) {
    HostTimeline* tl = unwrapTimeline(self, "Timeline.diff");
    if (!tl) return ev::undefined();
    if (a.size() < 2 || !ev::isString(a[0]) || !ev::isString(a[1])) {
        return ev::throwTypeError("Timeline.diff(refA, refB): two commit/branch strings required");
    }
    std::string hashA, hashB;
    if (!tl->resolveRef(ev::toUtf8(a[0]), hashA) || !tl->resolveRef(ev::toUtf8(a[1]), hashB)) {
        return ev::throwError("Timeline.diff: unknown commit or branch");
    }
    const CommitNode& cA = tl->commits.at(hashA);
    const CommitNode& cB = tl->commits.at(hashB);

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
            auto bA = tl->blobs.find(hA);
            auto bB = tl->blobs.find(hB);
            if (bA != tl->blobs.end() && bB != tl->blobs.end()) {
                populateTrackDiff(kind, bA->second, bB->second, entry);
            }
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

Value js_tl_exploreBranches(Value self, std::span<const Value> a) {
    HostTimeline* tl = unwrapTimeline(self, "Timeline.exploreBranches");
    if (!tl) return ev::undefined();
    if (a.size() < 2 || !ev::isString(a[0]) || !ev::isArray(a[1])) {
        return ev::throwTypeError("Timeline.exploreBranches(fromRef, candidates, opts?): invalid arguments");
    }
    std::string baseHash;
    if (!tl->resolveRef(ev::toUtf8(a[0]), baseHash)) {
        return ev::throwError("Timeline.exploreBranches: unknown base ref");
    }
    bool minimize = true;
    bool commitBest = false;
    if (a.size() >= 3 && ev::isObject(a[2])) {
        Value m = ev::getProperty(a[2], "minimize");
        if (ev::isBool(m)) minimize = ev::toBool(m);
        Value cb = ev::getProperty(a[2], "commitBest");
        if (ev::isBool(cb)) commitBest = ev::toBool(cb);
    }

    const std::string savedBranch = tl->currentBranch;
    const uint32_t count = jsArrayLen(a[1]);
    struct CandRes {
        std::string name;
        std::string hash;
        double score = 0.0;
        std::unique_ptr<ev::Persistent> meta;
    };
    std::vector<CandRes> results;
    results.reserve(count);

    for (uint32_t i = 0; i < count; ++i) {
        ev::Persistent cand(ev::getElement(a[1], i));
        if (!ev::isObject(cand.get())) {
            return ev::throwTypeError("Timeline.exploreBranches: each candidate must be { name, run }");
        }
        Value nameV = ev::getProperty(cand.get(), "name");
        Value runFn = ev::getProperty(cand.get(), "run");
        if (!ev::isString(nameV) || !ev::isFunction(runFn)) {
            return ev::throwTypeError("Timeline.exploreBranches: candidate requires string name and function run");
        }
        std::string cname = ev::toUtf8(nameV);

        uint32_t dummyRestored = 0;
        bool threw = false;
        Value exc = ev::undefined();
        std::string err;
        if (!doRestore(*tl, baseHash, dummyRestored, threw, exc, err)) {
            return threw ? ev::throwValue(exc) : ev::throwError(err);
        }
        tl->currentBranch = cname;
        tl->branches[cname] = baseHash;

        Value argv[1] = {self};
        auto r = ev::call(runFn, cand.get(), std::span<const Value>(argv, 1));
        if (r.thrown) return ev::throwValue(r.value);

        double score = 0.0;
        std::unique_ptr<ev::Persistent> meta;
        if (ev::isNumber(r.value)) {
            score = ev::toDouble(r.value);
        } else if (ev::isObject(r.value)) {
            Value sv = ev::getProperty(r.value, "score");
            if (!ev::isNumber(sv)) {
                return ev::throwTypeError("Timeline.exploreBranches: run() must return number or { score, meta? }");
            }
            score = ev::toDouble(sv);
            Value mv = ev::getProperty(r.value, "meta");
            if (!ev::isUndefined(mv)) meta = std::make_unique<ev::Persistent>(mv);
        } else {
            return ev::throwTypeError("Timeline.exploreBranches: run() must return number or { score, meta? }");
        }

        std::string candHash;
        if (!doCheckpoint(*tl, "explore:" + cname, candHash, threw, exc, err)) {
            return threw ? ev::throwValue(exc) : ev::throwError(err);
        }
        results.push_back(CandRes{cname, candHash, score, std::move(meta)});
    }

    std::stable_sort(results.begin(), results.end(), [minimize](const CandRes& x, const CandRes& y) {
        return minimize ? (x.score < y.score) : (x.score > y.score);
    });

    uint32_t dummyRestored = 0;
    bool threw = false;
    Value exc = ev::undefined();
    std::string err;
    if (commitBest && !results.empty()) {
        tl->currentBranch = results[0].name;
        if (!doRestore(*tl, results[0].hash, dummyRestored, threw, exc, err)) {
            return threw ? ev::throwValue(exc) : ev::throwError(err);
        }
    } else {
        tl->currentBranch = savedBranch;
        if (!doRestore(*tl, baseHash, dummyRestored, threw, exc, err)) {
            return threw ? ev::throwValue(exc) : ev::throwError(err);
        }
    }

    ev::Persistent resArr(ev::makeArray(static_cast<uint32_t>(results.size())));
    ev::Persistent bestObj(ev::null());
    for (size_t i = 0; i < results.size(); ++i) {
        ObjectBuilder item;
        item.set("name", ev::fromUtf8(results[i].name));
        item.set("branch", ev::fromUtf8(results[i].name));
        item.set("hash", ev::fromUtf8(results[i].hash));
        item.set("score", ev::fromDouble(results[i].score));
        if (results[i].meta) item.set("meta", results[i].meta->get());
        Value v = item.get();
        if (i == 0) bestObj.set(v);
        resArr.set(ev::setElement(resArr.get(), static_cast<uint32_t>(i), v));
    }

    ObjectBuilder out;
    out.set("fromHash", ev::fromUtf8(baseHash));
    out.set("best", bestObj.get());
    out.set("results", resArr.get());
    return out.get();
}

Value js_tl_exportDelta(Value self, std::span<const Value> a) {
    HostTimeline* tl = unwrapTimeline(self, "Timeline.exportDelta");
    if (!tl) return ev::undefined();
    std::unordered_set<std::string> known;
    std::string targetHash = tl->headHash;
    bool includeBranches = true;

    if (!a.empty() && ev::isObject(a[0])) {
        Value kh = ev::getProperty(a[0], "knownHashes");
        if (ev::isArray(kh)) {
            const uint32_t n = jsArrayLen(kh);
            for (uint32_t i = 0; i < n; ++i) {
                Value v = ev::getElement(kh, i);
                if (ev::isString(v)) known.insert(ev::toUtf8(v));
            }
        }
        Value tv = ev::getProperty(a[0], "target");
        if (ev::isString(tv) && !tl->resolveRef(ev::toUtf8(tv), targetHash)) {
            return ev::throwError("Timeline.exportDelta: unknown target ref");
        }
        Value ib = ev::getProperty(a[0], "includeBranches");
        if (ev::isBool(ib)) includeBranches = ev::toBool(ib);
    }

    std::vector<const CommitNode*> expCommits;
    std::unordered_set<std::string> seenCommits;
    std::set<std::string> expBlobHashes;
    auto collectFrom = [&](const std::string& start) {
        std::string cur = start;
        while (!cur.empty() && !known.count(cur) && !seenCommits.count(cur)) {
            seenCommits.insert(cur);
            auto it = tl->commits.find(cur);
            if (it == tl->commits.end()) break;
            expCommits.push_back(&it->second);
            for (const auto& [_, e] : it->second.entries) {
                if (!known.count(e.blobHash)) expBlobHashes.insert(e.blobHash);
            }
            cur = it->second.parent;
        }
    };
    collectFrom(targetHash);
    if (includeBranches) {
        for (const auto& [_, bh] : tl->branches) collectFrom(bh);
    }

    BinWriter bw;
    bw.bytes("BTL1", 4);
    bw.u32(1);
    bw.u32(static_cast<uint32_t>(expBlobHashes.size()));
    for (const std::string& bh : expBlobHashes) {
        const auto& data = tl->blobs.at(bh);
        bw.str32(bh);
        bw.u32(static_cast<uint32_t>(data.size()));
        bw.bytes(data.data(), data.size());
    }
    bw.u32(static_cast<uint32_t>(expCommits.size()));
    for (const CommitNode* c : expCommits) {
        bw.str32(c->hash);
        bw.str32(c->parent);
        bw.u64(c->seq);
        bw.u64(c->timestampMs);
        bw.str32(c->label);
        bw.u32(static_cast<uint32_t>(c->entries.size()));
        for (const auto& [name, e] : c->entries) {
            bw.str32(name);
            bw.str32(e.kind);
            bw.str32(e.blobHash);
            bw.u64(e.byteSize);
        }
    }
    if (includeBranches) {
        bw.u32(static_cast<uint32_t>(tl->branches.size()));
        for (const auto& [bn, bh] : tl->branches) { bw.str32(bn); bw.str32(bh); }
    } else {
        bw.u32(0);
    }
    bw.str32(targetHash);
    return makeUint8Array(bw.buf);
}

Value js_tl_applyDelta(Value self, std::span<const Value> a) {
    HostTimeline* tl = unwrapTimeline(self, "Timeline.applyDelta");
    if (!tl) return ev::undefined();
    if (a.empty()) return ev::throwTypeError("Timeline.applyDelta(bytes): Uint8Array required");
    auto ta = ev::typedArrayInfo(a[0]);
    if (!ta) return ev::throwTypeError("Timeline.applyDelta: expected Uint8Array");

    BinReader br{ta.data, ta.byteLength, 0};
    char magic[4] = {};
    uint32_t ver = 0, blobCount = 0, commitCount = 0, branchCount = 0;
    if (!br.fixed(magic, 4) || std::memcmp(magic, "BTL1", 4) != 0 || !br.u32(ver) || ver != 1) {
        return ev::throwError("Timeline.applyDelta: invalid delta header");
    }

    std::vector<std::pair<std::string, std::vector<uint8_t>>> stagedBlobs;
    if (!br.u32(blobCount)) return ev::throwError("Timeline.applyDelta: truncated blobCount");
    stagedBlobs.reserve(blobCount);
    for (uint32_t i = 0; i < blobCount; ++i) {
        std::string claimedHash;
        uint32_t len = 0;
        if (!br.str32(claimedHash) || !br.u32(len) || !br.avail(len)) {
            return ev::throwError("Timeline.applyDelta: truncated blob payload");
        }
        std::vector<uint8_t> data(br.data + br.pos, br.data + br.pos + len);
        br.pos += len;
        if (blake3Hex(data.data(), data.size()) != claimedHash) {
            return ev::throwError("Timeline.applyDelta: BLAKE3 blob hash mismatch (tampered delta)");
        }
        stagedBlobs.emplace_back(std::move(claimedHash), std::move(data));
    }

    std::vector<CommitNode> stagedCommits;
    if (!br.u32(commitCount)) return ev::throwError("Timeline.applyDelta: truncated commitCount");
    stagedCommits.reserve(commitCount);
    for (uint32_t i = 0; i < commitCount; ++i) {
        CommitNode c;
        uint32_t entryCount = 0;
        if (!br.str32(c.hash) || !br.str32(c.parent) || !br.u64(c.seq) || !br.u64(c.timestampMs) ||
            !br.str32(c.label) || !br.u32(entryCount)) {
            return ev::throwError("Timeline.applyDelta: truncated commit header");
        }
        for (uint32_t j = 0; j < entryCount; ++j) {
            std::string name;
            ManifestEntry e;
            if (!br.str32(name) || !br.str32(e.kind) || !br.str32(e.blobHash) || !br.u64(e.byteSize)) {
                return ev::throwError("Timeline.applyDelta: truncated manifest entry");
            }
            c.entries[std::move(name)] = std::move(e);
        }
        if (computeCommitHash(c) != c.hash) {
            return ev::throwError("Timeline.applyDelta: Merkle commit hash mismatch (tampered delta)");
        }
        stagedCommits.push_back(std::move(c));
    }

    std::vector<std::pair<std::string, std::string>> stagedBranches;
    if (!br.u32(branchCount)) return ev::throwError("Timeline.applyDelta: truncated branchCount");
    for (uint32_t i = 0; i < branchCount; ++i) {
        std::string bn, bh;
        if (!br.str32(bn) || !br.str32(bh)) return ev::throwError("Timeline.applyDelta: truncated branch");
        stagedBranches.emplace_back(std::move(bn), std::move(bh));
    }
    std::string targetHash;
    if (!br.str32(targetHash)) return ev::throwError("Timeline.applyDelta: truncated targetHash");

    uint32_t blobsAdded = 0, commitsAdded = 0, branchesUpdated = 0;
    for (auto& [h, data] : stagedBlobs) {
        if (!tl->blobs.count(h)) { tl->blobs.emplace(std::move(h), std::move(data)); ++blobsAdded; }
    }
    for (auto& c : stagedCommits) {
        if (c.seq >= tl->nextSeq) tl->nextSeq = c.seq + 1;
        if (!tl->commits.count(c.hash)) { tl->commits.emplace(c.hash, std::move(c)); ++commitsAdded; }
    }
    for (auto& [bn, bh] : stagedBranches) { tl->branches[bn] = bh; ++branchesUpdated; }
    if (!targetHash.empty() && tl->commits.count(targetHash)) {
        tl->headHash = targetHash;
        tl->branches[tl->currentBranch] = targetHash;
    }

    ObjectBuilder out;
    out.set("headHash", ev::fromUtf8(tl->headHash));
    out.set("blobsAdded", ev::fromDouble(static_cast<double>(blobsAdded)));
    out.set("commitsAdded", ev::fromDouble(static_cast<double>(commitsAdded)));
    out.set("branchesUpdated", ev::fromDouble(static_cast<double>(branchesUpdated)));
    return out.get();
}

Value js_timeline_create(Value, std::span<const Value>) {
    return g_timelineClass.createInstance(std::make_unique<HostTimeline>());
}

void decorateTimeline(ObjectBuilder& proto) {
    proto.def("trackDynamics", 3, &js_tl_trackDynamics);
    proto.def("trackScene", 2, &js_tl_trackScene);
    proto.def("trackTable", 2, &js_tl_trackTable);
    proto.def("trackState", 3, &js_tl_trackState);
    proto.def("checkpoint", 1, &js_tl_checkpoint);
    proto.def("restore", 1, &js_tl_restore);
    proto.def("branch", 2, &js_tl_branch);
    proto.def("checkout", 1, &js_tl_checkout);
    proto.def("branches", 0, &js_tl_branches);
    proto.def("head", 0, &js_tl_head);
    proto.def("history", 2, &js_tl_history);
    proto.def("stats", 0, &js_tl_stats);
    proto.def("diff", 2, &js_tl_diff);
    proto.def("exploreBranches", 3, &js_tl_exploreBranches);
    proto.def("exportDelta", 1, &js_tl_exportDelta);
    proto.def("applyDelta", 1, &js_tl_applyDelta);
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
