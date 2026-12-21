// bro.timeline — Counterfactual exploration, 3-way Merkle DAG merge,
// rollback-integrated branch optimization, and tamper-/completeness-checked
// wire delta synchronization.

#include "bronze_host/native_timeline_internal.h"

#include <algorithm>
#include <cstring>
#include <set>
#include <unordered_set>

namespace bro::bronze_host::timeline_detail {

namespace {

const CommitNode* findCommit(const HostTimeline& tl, const std::string& h) {
    auto it = tl.commits.find(h);
    return it == tl.commits.end() ? nullptr : &it->second;
}

// Breadth-first walk over parent and mergeParent links from every hash in `start`.
// `visit(hash)` returns false to stop expanding past that commit.
template <class Visit>
void walkAncestors(const HostTimeline& tl, std::vector<std::string> start, Visit&& visit) {
    std::unordered_set<std::string> seen;
    std::vector<std::string> next;
    while (!start.empty()) {
        next.clear();
        for (std::string& h : start) {
            if (h.empty() || !seen.insert(h).second) continue;
            if (!visit(h)) continue;
            if (const CommitNode* c = findCommit(tl, h)) {
                c->forEachParent([&](const std::string& p) { next.push_back(p); });
            }
        }
        start.swap(next);
    }
}

// Lowest common ancestor of two commits over the merge DAG: among the common
// ancestors, those not reachable from another common ancestor; ties (criss-cross
// merges) go to the highest seq, then the smallest hash, so the pick is stable.
std::string findCommonAncestor(const HostTimeline& tl, const std::string& hA, const std::string& hB) {
    std::unordered_set<std::string> ancestorsA;
    walkAncestors(tl, {hA}, [&](const std::string& h) { ancestorsA.insert(h); return true; });

    std::vector<std::string> frontier;
    walkAncestors(tl, {hB}, [&](const std::string& h) {
        if (ancestorsA.count(h)) { frontier.push_back(h); return false; }
        return true;
    });
    if (frontier.size() <= 1) return frontier.empty() ? "" : frontier[0];

    std::vector<std::string> parentsOfFrontier;
    for (const std::string& h : frontier) {
        if (const CommitNode* c = findCommit(tl, h)) {
            c->forEachParent([&](const std::string& p) { parentsOfFrontier.push_back(p); });
        }
    }
    std::unordered_set<std::string> below;
    walkAncestors(tl, std::move(parentsOfFrontier), [&](const std::string& h) { below.insert(h); return true; });

    std::string best;
    uint64_t bestSeq = 0;
    for (const std::string& h : frontier) {
        if (below.count(h)) continue;
        const CommitNode* c = findCommit(tl, h);
        const uint64_t seq = c ? c->seq : 0;
        if (best.empty() || seq > bestSeq || (seq == bestSeq && h < best)) {
            best = h;
            bestSeq = seq;
        }
    }
    return best;
}

// exploreBranches / optimizeBranch point `name` at the base commit. That is only
// allowed for a new branch, or one already there; anything else would drop commits.
bool branchWouldBeReset(const HostTimeline& tl, const std::string& name, const std::string& baseHash) {
    auto it = tl.branches.find(name);
    return it != tl.branches.end() && !it->second.empty() && it->second != baseHash;
}

// Put the caller back on `branch` at `hash` after a failed exploration, then rethrow
// `pending` (or `err` when there is no JS exception).
Value restoreAndRethrow(HostTimeline& tl, const std::string& branch, const std::string& hash,
                        const ev::Persistent& pending, bool pendingIsJs, const std::string& err) {
    tl.currentBranch = branch;
    uint32_t restored = 0;
    bool threw2 = false;
    Value exc2 = ev::undefined();
    std::string err2;
    doRestore(tl, hash, restored, threw2, exc2, err2);
    return pendingIsJs ? ev::throwValue(pending.get()) : ev::throwError(err);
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

    // Validate every candidate before touching the timeline.
    std::vector<std::unique_ptr<ev::Persistent>> cands;
    std::vector<std::string> names;
    std::set<std::string> nameSet;
    for (uint32_t i = 0; i < count; ++i) {
        auto cand = std::make_unique<ev::Persistent>(ev::getElement(a[1], i));
        if (!ev::isObject(cand->get())) {
            return ev::throwTypeError("Timeline.exploreBranches: each candidate must be { name, run }");
        }
        Value nameV = ev::getProperty(cand->get(), "name");
        Value runFn = ev::getProperty(cand->get(), "run");
        if (!ev::isString(nameV) || !ev::isFunction(runFn)) {
            return ev::throwTypeError("Timeline.exploreBranches: candidate requires string name and function run");
        }
        std::string cname = ev::toUtf8(nameV);
        if (!nameSet.insert(cname).second) {
            return ev::throwError("Timeline.exploreBranches: candidate name '" + cname + "' is used twice");
        }
        if (branchWouldBeReset(*tl, cname, baseHash)) {
            return ev::throwError("Timeline.exploreBranches: branch '" + cname +
                                  "' already exists at another commit; pick a new candidate name");
        }
        cands.push_back(std::move(cand));
        names.push_back(std::move(cname));
    }

    for (uint32_t i = 0; i < count; ++i) {
        const std::string& cname = names[i];
        const Value candV = cands[i]->get();
        uint32_t dummyRestored = 0;
        bool threw = false;
        Value exc = ev::undefined();
        std::string err;
        if (!doRestore(*tl, baseHash, dummyRestored, threw, exc, err)) {
            ev::Persistent pending(exc);
            return restoreAndRethrow(*tl, savedBranch, baseHash, pending, threw, err);
        }
        tl->currentBranch = cname;
        tl->branches[cname] = baseHash;

        Value argv[1] = {self};
        auto r = ev::call(ev::getProperty(candV, "run"), candV, std::span<const Value>(argv, 1));
        if (r.thrown) {
            ev::Persistent pending(r.value);
            return restoreAndRethrow(*tl, savedBranch, baseHash, pending, true, "");
        }

        double score = 0.0;
        std::unique_ptr<ev::Persistent> meta;
        bool badReturn = false;
        if (ev::isNumber(r.value)) {
            score = ev::toDouble(r.value);
        } else if (ev::isObject(r.value)) {
            Value sv = ev::getProperty(r.value, "score");
            if (ev::isNumber(sv)) {
                score = ev::toDouble(sv);
                Value mv = ev::getProperty(r.value, "meta");
                if (!ev::isUndefined(mv)) meta = std::make_unique<ev::Persistent>(mv);
            } else {
                badReturn = true;
            }
        } else {
            badReturn = true;
        }
        if (badReturn) {
            tl->currentBranch = savedBranch;
            doRestore(*tl, baseHash, dummyRestored, threw, exc, err);
            return ev::throwTypeError("Timeline.exploreBranches: run() must return number or { score, meta? }");
        }

        std::string candHash;
        if (!doCheckpoint(*tl, "explore:" + cname, candHash, threw, exc, err)) {
            ev::Persistent pending(exc);
            return restoreAndRethrow(*tl, savedBranch, baseHash, pending, threw, err);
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

Value js_tl_optimizeBranch(Value self, std::span<const Value> a) {
    HostTimeline* tl = unwrapTimeline(self, "Timeline.optimizeBranch");
    if (!tl) return ev::undefined();
    if (a.size() < 3 || !ev::isString(a[0]) || !ev::isString(a[1]) || !ev::isFunction(a[2])) {
        return ev::throwTypeError("Timeline.optimizeBranch(fromRef, branchName, runFn, opts?): invalid arguments");
    }
    std::string baseHash;
    if (!tl->resolveRef(ev::toUtf8(a[0]), baseHash)) {
        return ev::throwError("Timeline.optimizeBranch: unknown fromRef");
    }
    const std::string bname = ev::toUtf8(a[1]);
    bool commit = true;
    std::string label = "optimize:" + bname;
    if (a.size() >= 4 && ev::isObject(a[3])) {
        Value cv = ev::getProperty(a[3], "commit");
        if (ev::isBool(cv)) commit = ev::toBool(cv);
        Value lv = ev::getProperty(a[3], "label");
        if (ev::isString(lv)) label = ev::toUtf8(lv);
    }

    if (branchWouldBeReset(*tl, bname, baseHash)) {
        return ev::throwError("Timeline.optimizeBranch: branch '" + bname +
                              "' already exists at another commit; pick a new branch name");
    }

    const std::string savedBranch = tl->currentBranch;
    uint32_t dummyRestored = 0;
    bool threw = false;
    Value exc = ev::undefined();
    std::string err;
    if (!doRestore(*tl, baseHash, dummyRestored, threw, exc, err)) {
        ev::Persistent pending(exc);
        return restoreAndRethrow(*tl, savedBranch, baseHash, pending, threw, err);
    }
    tl->currentBranch = bname;
    tl->branches[bname] = baseHash;

    Value argv[1] = {self};
    auto r = ev::call(a[2], self, std::span<const Value>(argv, 1));
    if (r.thrown) {
        ev::Persistent pending(r.value);
        return restoreAndRethrow(*tl, savedBranch, baseHash, pending, true, "");
    }
    ev::Persistent retVal(r.value);

    std::string newHash;
    if (!doCheckpoint(*tl, label, newHash, threw, exc, err)) {
        ev::Persistent pending(exc);
        return restoreAndRethrow(*tl, savedBranch, baseHash, pending, threw, err);
    }
    if (!commit) {
        tl->currentBranch = savedBranch;
        if (!doRestore(*tl, baseHash, dummyRestored, threw, exc, err)) {
            return threw ? ev::throwValue(exc) : ev::throwError(err);
        }
    }

    ObjectBuilder out;
    out.set("branch", ev::fromUtf8(bname));
    out.set("fromHash", ev::fromUtf8(baseHash));
    out.set("hash", ev::fromUtf8(newHash));
    out.set("committed", ev::fromBool(commit));
    out.set("result", retVal.get());
    return out.get();
}

Value js_tl_merge(Value self, std::span<const Value> a) {
    HostTimeline* tl = unwrapTimeline(self, "Timeline.merge");
    if (!tl) return ev::undefined();
    if (a.empty() || !ev::isString(a[0])) {
        return ev::throwTypeError("Timeline.merge(otherRef, opts?): branch or commit hash required");
    }
    if (tl->headHash.empty()) return ev::throwError("Timeline.merge: current timeline has no head commit");

    const std::string otherRef = ev::toUtf8(a[0]);
    std::string theirsHash;
    if (!tl->resolveRef(otherRef, theirsHash)) {
        return ev::throwError("Timeline.merge: unknown ref '" + otherRef + "'");
    }
    const std::string oursHash = tl->headHash;

    std::string strategy = "fail"; // "fail" | "ours" | "theirs"
    std::string label = "merge:" + otherRef;
    ev::Persistent resolverFn(ev::undefined());
    if (a.size() >= 2 && ev::isObject(a[1])) {
        ev::Persistent opts(a[1]);
        Value sv = ev::getProperty(opts.get(), "strategy");
        if (ev::isString(sv)) strategy = ev::toUtf8(sv);
        Value lv = ev::getProperty(opts.get(), "label");
        if (ev::isString(lv)) label = ev::toUtf8(lv);
        Value rf = ev::getProperty(opts.get(), "resolver");
        if (ev::isFunction(rf)) resolverFn.set(rf);
    }

    const std::string baseHash = findCommonAncestor(*tl, oursHash, theirsHash);
    if (oursHash == theirsHash || baseHash == theirsHash) {
        ObjectBuilder out;
        out.set("merged", ev::fromBool(true));
        out.set("fastForward", ev::fromBool(false));
        out.set("upToDate", ev::fromBool(true));
        out.set("hash", ev::fromUtf8(oursHash));
        out.set("baseHash", ev::fromUtf8(baseHash));
        out.set("conflicts", ev::makeArray(0));
        return out.get();
    }

    // Fast-forward when ours is an ancestor of theirs
    if (baseHash == oursHash) {
        uint32_t restored = 0;
        bool threw = false;
        Value exc = ev::undefined();
        std::string err;
        if (!doRestore(*tl, theirsHash, restored, threw, exc, err)) {
            return threw ? ev::throwValue(exc) : ev::throwError(err);
        }
        tl->branches[tl->currentBranch] = theirsHash;
        tl->persistBranchPointer(tl->currentBranch, theirsHash);
        ObjectBuilder out;
        out.set("merged", ev::fromBool(true));
        out.set("fastForward", ev::fromBool(true));
        out.set("upToDate", ev::fromBool(false));
        out.set("hash", ev::fromUtf8(theirsHash));
        out.set("baseHash", ev::fromUtf8(baseHash));
        out.set("conflicts", ev::makeArray(0));
        return out.get();
    }

    const CommitNode& cOurs = tl->commits.at(oursHash);
    const CommitNode& cTheirs = tl->commits.at(theirsHash);
    const CommitNode* cBase = baseHash.empty() ? nullptr : &tl->commits.at(baseHash);

    std::set<std::string> allTracks;
    for (const auto& [k, _] : cOurs.entries) allTracks.insert(k);
    for (const auto& [k, _] : cTheirs.entries) allTracks.insert(k);
    if (cBase) for (const auto& [k, _] : cBase->entries) allTracks.insert(k);

    CommitNode merged;
    merged.parent = oursHash;
    merged.mergeParent = theirsHash;
    merged.label = label;
    merged.seq = tl->nextSeq;
    merged.timestampMs = nowMs();

    std::vector<std::string> conflicts;
    std::vector<std::string> resolvedFromTheirs;

    for (const std::string& name : allTracks) {
        auto itB = cBase ? cBase->entries.find(name) : cOurs.entries.end();
        const bool hasB = cBase && itB != cBase->entries.end();
        auto itO = cOurs.entries.find(name);
        const bool hasO = itO != cOurs.entries.end();
        auto itT = cTheirs.entries.find(name);
        const bool hasT = itT != cTheirs.entries.end();

        const std::string hB = hasB ? itB->second.blobHash : "";
        const std::string hO = hasO ? itO->second.blobHash : "";
        const std::string hT = hasT ? itT->second.blobHash : "";

        if (hO == hT) {
            if (hasO) merged.entries[name] = itO->second;
            continue;
        }
        if (hO == hB) {
            if (hasT) { merged.entries[name] = itT->second; resolvedFromTheirs.push_back(name); }
            continue;
        }
        if (hT == hB) {
            if (hasO) merged.entries[name] = itO->second;
            continue;
        }

        // True 3-way conflict: both ours and theirs modified this track differently since base!
        std::string pick = strategy;
        if (ev::isFunction(resolverFn.get())) {
            ObjectBuilder info;
            info.set("track", ev::fromUtf8(name));
            info.set("baseHash", ev::fromUtf8(hB));
            info.set("oursHash", ev::fromUtf8(hO));
            info.set("theirsHash", ev::fromUtf8(hT));
            Value argv[2] = {ev::fromUtf8(name), info.get()};
            auto r = ev::call(resolverFn.get(), self, std::span<const Value>(argv, 2));
            if (r.thrown) return ev::throwValue(r.value);
            if (ev::isString(r.value)) pick = ev::toUtf8(r.value);
        }

        if (pick == "ours") {
            if (hasO) merged.entries[name] = itO->second;
        } else if (pick == "theirs") {
            if (hasT) { merged.entries[name] = itT->second; resolvedFromTheirs.push_back(name); }
        } else {
            conflicts.push_back(name);
        }
    }

    ev::Persistent confArr(ev::makeArray(static_cast<uint32_t>(conflicts.size())));
    for (size_t i = 0; i < conflicts.size(); ++i) {
        confArr.set(ev::setElement(confArr.get(), static_cast<uint32_t>(i), ev::fromUtf8(conflicts[i])));
    }

    if (!conflicts.empty()) {
        ObjectBuilder out;
        out.set("merged", ev::fromBool(false));
        out.set("fastForward", ev::fromBool(false));
        out.set("baseHash", ev::fromUtf8(baseHash));
        out.set("oursHash", ev::fromUtf8(oursHash));
        out.set("theirsHash", ev::fromUtf8(theirsHash));
        out.set("conflicts", confArr.get());
        return out.get();
    }

    tl->nextSeq++;
    merged.hash = computeCommitHash(merged);
    const std::string mHash = merged.hash;
    tl->persistCommitAndBranch(merged);
    tl->commits[mHash] = std::move(merged);
    tl->headHash = mHash;
    tl->branches[tl->currentBranch] = mHash;

    uint32_t restored = 0;
    bool threw = false;
    Value exc = ev::undefined();
    std::string err;
    if (!doRestore(*tl, mHash, restored, threw, exc, err)) {
        return threw ? ev::throwValue(exc) : ev::throwError(err);
    }

    ev::Persistent fromTheirsArr(ev::makeArray(static_cast<uint32_t>(resolvedFromTheirs.size())));
    for (size_t i = 0; i < resolvedFromTheirs.size(); ++i) {
        fromTheirsArr.set(ev::setElement(fromTheirsArr.get(), static_cast<uint32_t>(i), ev::fromUtf8(resolvedFromTheirs[i])));
    }

    ObjectBuilder out;
    out.set("merged", ev::fromBool(true));
    out.set("fastForward", ev::fromBool(false));
    out.set("upToDate", ev::fromBool(false));
    out.set("hash", ev::fromUtf8(mHash));
    out.set("baseHash", ev::fromUtf8(baseHash));
    out.set("conflicts", confArr.get());
    out.set("takenFromTheirs", fromTheirsArr.get());
    out.set("restoredTracks", ev::fromDouble(static_cast<double>(restored)));
    return out.get();
}

Value js_tl_knownHashes(Value self, std::span<const Value>) {
    HostTimeline* tl = unwrapTimeline(self, "Timeline.knownHashes");
    if (!tl) return ev::undefined();
    std::set<std::string> all;
    for (const auto& [h, _] : tl->commits) all.insert(h);
    for (const auto& [h, _] : tl->blobs) all.insert(h);
    ev::Persistent arr(ev::makeArray(static_cast<uint32_t>(all.size())));
    uint32_t i = 0;
    for (const std::string& h : all) arr.set(ev::setElement(arr.get(), i++, ev::fromUtf8(h)));
    return arr.get();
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
        std::vector<std::string> stack{start};
        while (!stack.empty()) {
            std::string cur = std::move(stack.back());
            stack.pop_back();
            if (cur.empty() || known.count(cur) || !seenCommits.insert(cur).second) continue;
            auto it = tl->commits.find(cur);
            if (it == tl->commits.end()) continue;
            expCommits.push_back(&it->second);
            for (const auto& [_, e] : it->second.entries) {
                if (!known.count(e.blobHash)) expBlobHashes.insert(e.blobHash);
            }
            it->second.forEachParent([&](const std::string& p) { stack.push_back(p); });
        }
    };
    collectFrom(targetHash);
    if (includeBranches) {
        for (const auto& [_, bh] : tl->branches) collectFrom(bh);
    }

    // BTL1 version 2 adds each commit's mergeParent after its parent.
    BinWriter bw;
    bw.bytes("BTL1", 4);
    bw.u32(2);
    bw.u32(static_cast<uint32_t>(expBlobHashes.size()));
    for (const std::string& bh : expBlobHashes) {
        const auto* data = tl->getBlob(bh);
        if (!data) return ev::throwError("Timeline.exportDelta: missing blob '" + bh + "'");
        bw.str32(bh);
        bw.u32(static_cast<uint32_t>(data->size()));
        bw.bytes(data->data(), data->size());
    }
    bw.u32(static_cast<uint32_t>(expCommits.size()));
    for (const CommitNode* c : expCommits) {
        bw.str32(c->hash);
        bw.str32(c->parent);
        bw.str32(c->mergeParent);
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
    if (!br.fixed(magic, 4) || std::memcmp(magic, "BTL1", 4) != 0 || !br.u32(ver) || (ver != 1 && ver != 2)) {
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
        if (!br.str32(c.hash) || !br.str32(c.parent) || (ver >= 2 && !br.str32(c.mergeParent)) ||
            !br.u64(c.seq) || !br.u64(c.timestampMs) || !br.str32(c.label) || !br.u32(entryCount)) {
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

    std::unordered_map<std::string, const CommitNode*> stagedByHash;
    std::unordered_set<std::string> stagedBlobHashes;
    for (const auto& c : stagedCommits) stagedByHash.emplace(c.hash, &c);
    for (const auto& [h, _] : stagedBlobs) stagedBlobHashes.insert(h);
    auto lookup = [&](const std::string& h) -> const CommitNode* {
        auto it = stagedByHash.find(h);
        return it != stagedByHash.end() ? it->second : findCommit(*tl, h);
    };
    auto haveCommit = [&](const std::string& h) { return lookup(h) != nullptr; };
    for (const auto& c : stagedCommits) {
        std::string missingParent;
        c.forEachParent([&](const std::string& p) {
            if (missingParent.empty() && !haveCommit(p)) missingParent = p;
        });
        if (!missingParent.empty()) {
            return ev::throwError("Timeline.applyDelta: commit '" + c.hash + "' has parent '" + missingParent +
                                  "', which neither the delta nor this timeline has");
        }
        for (const auto& [name, e] : c.entries) {
            if (!stagedBlobHashes.count(e.blobHash) && !tl->getBlob(e.blobHash)) {
                return ev::throwError("Timeline.applyDelta: commit '" + c.hash + "' needs blob '" + e.blobHash +
                                      "' for '" + name + "', which neither the delta nor this timeline has");
            }
        }
    }
    for (const auto& [bn, bh] : stagedBranches) {
        if (!bh.empty() && !haveCommit(bh)) {
            return ev::throwError("Timeline.applyDelta: branch '" + bn + "' points at unknown commit '" + bh + "'");
        }
    }
    if (!targetHash.empty() && !haveCommit(targetHash)) {
        return ev::throwError("Timeline.applyDelta: target '" + targetHash + "' is not a known commit");
    }

    // Plan branch and head moves before mutating anything. A pointer only moves
    // forward: to a tip that has the local one as an ancestor (or where there was
    // none). Any other non-empty incoming tip (behind or diverged) leaves the local
    // tip and is reported in `branchesKept`.
    std::map<std::string, std::string> newTips;
    std::vector<std::string> kept;
    auto localTip = [&](const std::string& bn, std::string& out) {
        if (auto it = newTips.find(bn); it != newTips.end()) { out = it->second; return true; }
        if (auto it = tl->branches.find(bn); it != tl->branches.end()) { out = it->second; return true; }
        return false;
    };
    auto planMove = [&](const std::string& bn, const std::string& incoming) {
        std::string local;
        if (!localTip(bn, local)) { newTips[bn] = incoming; return; }
        if (incoming.empty() || incoming == local) return;
        if (local.empty() || isAncestorOf(local, incoming, lookup)) {
            newTips[bn] = incoming;
        } else if (std::find(kept.begin(), kept.end(), bn) == kept.end()) {
            kept.push_back(bn);
        }
    };
    for (const auto& [bn, bh] : stagedBranches) planMove(bn, bh);
    std::string newHead = tl->headHash;
    if (!targetHash.empty()) {
        planMove(tl->currentBranch, targetHash);
        if (newHead.empty() || isAncestorOf(newHead, targetHash, lookup)) newHead = targetHash;
    }

    uint32_t blobsAdded = 0, commitsAdded = 0, branchesUpdated = 0;
    for (auto& [h, data] : stagedBlobs) {
        if (!tl->blobs.count(h)) {
            if (tl->casStore) tl->casStore->put_chunk(data.data(), data.size());
            tl->blobs.emplace(std::move(h), std::move(data));
            ++blobsAdded;
        }
    }
    for (auto& c : stagedCommits) {
        if (c.seq >= tl->nextSeq) tl->nextSeq = c.seq + 1;
        if (!tl->commits.count(c.hash)) {
            if (tl->casStore) {
                std::vector<uint8_t> raw = serializeCommitNode(c);
                auto ch = tl->casStore->put_chunk(raw.data(), raw.size());
                tl->commitChunkByCommitHash[c.hash] = ch;
                tl->casStore->register_root("commit:" + c.hash, ch);
            }
            tl->commits.emplace(c.hash, std::move(c));
            ++commitsAdded;
        }
    }
    for (const auto& [bn, bh] : newTips) {
        auto it = tl->branches.find(bn);
        if (it != tl->branches.end() && it->second == bh) continue;
        tl->branches[bn] = bh;
        tl->persistBranchPointer(bn, bh);
        ++branchesUpdated;
    }
    if (newHead != tl->headHash) {
        tl->headHash = newHead;
        if (tl->casStore) {
            auto it = tl->commitChunkByCommitHash.find(newHead);
            if (it != tl->commitChunkByCommitHash.end()) tl->casStore->register_root("head", it->second);
        }
    }

    ev::Persistent keptArr(ev::makeArray(static_cast<uint32_t>(kept.size())));
    for (size_t i = 0; i < kept.size(); ++i) {
        keptArr.set(ev::setElement(keptArr.get(), static_cast<uint32_t>(i), ev::fromUtf8(kept[i])));
    }

    ObjectBuilder out;
    out.set("headHash", ev::fromUtf8(tl->headHash));
    out.set("blobsAdded", ev::fromDouble(static_cast<double>(blobsAdded)));
    out.set("commitsAdded", ev::fromDouble(static_cast<double>(commitsAdded)));
    out.set("branchesUpdated", ev::fromDouble(static_cast<double>(branchesUpdated)));
    out.set("branchesKept", keptArr.get());
    return out.get();
}

}  // namespace

void decorateTimelineSyncMethods(ObjectBuilder& proto) {
    proto.def("exploreBranches", 3, &js_tl_exploreBranches);
    proto.def("optimizeBranch", 4, &js_tl_optimizeBranch);
    proto.def("merge", 2, &js_tl_merge);
    proto.def("knownHashes", 0, &js_tl_knownHashes);
    proto.def("exportDelta", 1, &js_tl_exportDelta);
    proto.def("applyDelta", 1, &js_tl_applyDelta);
}

}  // namespace bro::bronze_host::timeline_detail
