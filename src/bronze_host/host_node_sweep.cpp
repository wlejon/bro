// The detached-tree sweep. host_node_sweep.h carries the design; this is the
// candidate discovery, per-frame budgeted slice, and the policy for when the
// sweep may ask the heap to collect. Group weak-link mechanics and promotion
// live in host_node_sweep_groups.cpp.

#include "bronze_host/host_node_sweep_internal.h"
#include "bronze_host/bronze_host.h"
#include "bronze_host/host_brokit.h"
#include "bronze_host/host_document.h"
#include "bronze_host/host_gc.h"
#include "bronze_host/host_globals_internal.h"

#include "dom/document.h"
#include "dom/element.h"
#include "dom/node.h"
#include "dom/shadow_root.h"
#include "layout/el_terminal.h"
#include "layout/el_video.h"
#include "layout/image_loading.h"
#include "util/log.h"

#include <algorithm>
#include <chrono>
#include <memory>
#include <unordered_set>
#include <vector>

namespace bro::bronze_host {

namespace {

using namespace sweep_detail;

// ---------------------------------------------------------------------------
// Policy
// ---------------------------------------------------------------------------

// A frame's slice: a tenth of the frame, one to three milliseconds at display
// rates. A headless step of a second or more is not a frame anyone watches,
// and gets up to fifty so a test's few long steps finish the work.
constexpr double kBudgetFraction = 0.1;
constexpr double kMinBudgetMs = 1.0;
constexpr double kMaxFrameBudgetMs = 3.0;
constexpr double kLongStepMs = 100.0;
constexpr double kMaxLongStepBudgetMs = 50.0;
// Fresh trees share a group up to this many.
constexpr size_t kBatchTrees = 256;
// Deferred trees are scanned for due entries at most this often.
constexpr double kLaterScanMs = 500.0;
// Demoted trees wait for the heap's own full collection, which a program that
// keeps allocating reaches on its own. The sweep asks for one itself — the one
// hitch it may cause — only when the nodes waiting are many and have waited a
// while, or have waited very long.
constexpr double kForceCollectAfterMs = 10000.0;
constexpr size_t kForceCollectNodes = 50000;
constexpr double kForceCollectAnywayMs = 60000.0;
// A quiet host — no rAF, microtask or brokit work pending, and no trees
// detached — is not drawing anything, so a collection costs it nothing anyone
// sees. After this long quiet the sweep collects for trees demoted since its
// last quiet collection. It is the idle GC's rule, and stands in for it where
// the idle GC cannot run: inside a host eval, which is where a headless script
// steps time.
constexpr double kQuietCollectMs = 1000.0;
// A host that detaches trees without ever pausing (a timer rebuilding a panel
// every frame, a list re-filled as it scrolls) is never quiet, and the heap may
// not reach a full collection of its own for a long while: once this many
// nodes have waited this long, the sweep collects, at most this often.
constexpr double kBusyCollectMs = 2000.0;
constexpr size_t kBusyCollectNodes = 2000;

// ---------------------------------------------------------------------------
// Trees & Candidates
// ---------------------------------------------------------------------------

// A node's subtree as the sweep sees it: its children, and the template
// content and shadow root its elements own by pointer.
template <typename Fn>
void walkTree(dom::Node* root, Fn&& fn) {
    std::vector<dom::Node*> stack{root};
    while (!stack.empty()) {
        dom::Node* n = stack.back();
        stack.pop_back();
        fn(n);
        for (dom::Node* c : n->childNodes()) stack.push_back(c);
        if (auto* el = dynamic_cast<dom::Element*>(n)) {
            if (dom::Element* content = el->templateContent()) stack.push_back(content);
            if (dom::ShadowRoot* sr = el->shadowRoot()) stack.push_back(sr);
        }
    }
}

// Something outside JavaScript still needs this tree: a MutationObserver
// watching or reporting a node of it, a <video>/<audio> that is playing, a
// <terminal> whose child is running, or an element with an event still due —
// an <img> whose load is in flight or whose load / error is queued. A
// browser keeps those alive; three.js's ImageLoader holds its detached <img>
// only through the listeners it is waiting to call.
bool heldNatively(dom::Node* n, HostNodeState* st) {
    if (st && hostObserversHold(st)) return true;
    if (auto* el = dynamic_cast<dom::Element*>(n)) {
        if (el->queuedEventTasks() > 0 || layout::imageLoadInFlight(el)) return true;
        if (layout::ElVideo* v = el->videoControl()) {
            if (v->isPlaying() || v->hasPendingEvents()) return true;
        }
        // A <terminal> whose child still runs: its `exit` event is still due.
        if (layout::ElTerminal* t = el->terminalControl()) {
            if (t->running()) return true;
        }
    }
    return false;
}

void examineParsedDoc(dom::Document* doc) {
    SweepState& s = sweep();
    if (!dom::Document::isLiveDocument(doc) || !isParsedDocument(doc)) return;
    if (parsedDocumentSweepGroup(doc) || s.batchRoots.count(doc)) return;
    std::vector<HostNodeState*> members;
    bool held = false;
    bool inGroup = false;
    bool alone = parsedDocumentSweepAlone(doc);
    size_t nodes = 1;
    auto inspectSubtree = [&](dom::Node* subRoot, bool isDetachedSubtree) {
        std::vector<HostNodeState*> subMembers;
        bool subHeld = false;
        bool subInGroup = false;
        bool subAlone = false;
        size_t subNodes = 0;
        walkTree(subRoot, [&](dom::Node* n) {
            ++subNodes;
            HostNodeState* st = hostNodeStateIfAny(n);
            if (st && st->sweepGroup) subInGroup = true;
            if (heldNatively(n, st)) subHeld = true;
            if (st && !ev::isUndefined(st->jsObj.get())) {
                subMembers.push_back(st);
                if (st->sweepAlone) subAlone = true;
            }
        });
        if (isDetachedSubtree && !subInGroup && !subHeld && subMembers.empty()) {
            doc->freeDetachedTree(subRoot);
            ++s.stats.treesFreed;
            return;
        }
        nodes += subNodes;
        if (subInGroup) inGroup = true;
        if (subHeld) held = true;
        if (subAlone) alone = true;
        members.insert(members.end(), subMembers.begin(), subMembers.end());
    };
    if (dom::Element* docEl = doc->documentElement()) inspectSubtree(docEl, false);
    std::vector<dom::Node*> detached;
    doc->collectDetachedRoots(detached);
    for (dom::Node* r : detached) inspectSubtree(r, true);

    ev::Persistent* docSlot = hostDocumentWrapperSlot(doc);
    const bool hasDocWrapper = docSlot && !ev::isUndefined(docSlot->get());
    if (inGroup) return;
    if (held) {
        defer(doc, nullptr);
        return;
    }
    if (members.empty() && !hasDocWrapper) {
        destroyParsedDocument(doc);
        ++s.stats.treesFreed;
        return;
    }
    if (alone) {
        auto g = std::make_unique<SweepGroup>();
        g->trees.push_back({doc, nullptr});
        g->docs.push_back(doc);
        g->members = std::move(members);
        g->nodes = nodes;
        demoteOrDefer(std::move(g));
        return;
    }
    if (!s.batch) s.batch = std::make_unique<SweepGroup>();
    s.batch->trees.push_back({doc, nullptr});
    s.batch->docs.push_back(doc);
    s.batch->nodes += nodes;
    s.batch->members.insert(s.batch->members.end(), members.begin(), members.end());
    s.batchRoots.insert(doc);
    if (s.batch->trees.size() >= kBatchTrees) flushBatch();
}

void examine(dom::Document* doc, dom::Node* root) {
    if (!root) {
        examineParsedDoc(doc);
        return;
    }
    SweepState& s = sweep();
    if (!dom::Document::isLiveDocument(doc) || !doc->ownsNode(root)) return;
    if (!doc->isDetachedRoot(root) || s.batchRoots.count(root)) return;
    std::vector<HostNodeState*> members;
    bool held = false;
    bool inGroup = false;
    bool alone = false;
    size_t nodes = 0;
    walkTree(root, [&](dom::Node* n) {
        ++nodes;
        HostNodeState* st = hostNodeStateIfAny(n);
        if (st && st->sweepGroup) inGroup = true;
        if (heldNatively(n, st)) held = true;
        if (st && !ev::isUndefined(st->jsObj.get())) {
            members.push_back(st);
            if (st->sweepAlone) alone = true;
        }
    });
    // Part of a demoted tree: its group looks at it again when it ends.
    if (inGroup) return;
    if (held) {
        defer(doc, root);
        return;
    }
    if (members.empty()) {
        doc->freeDetachedTree(root);
        ++s.stats.treesFreed;
        return;
    }
    if (alone) {
        auto g = std::make_unique<SweepGroup>();
        g->trees.push_back({doc, root});
        g->members = std::move(members);
        g->nodes = nodes;
        demoteOrDefer(std::move(g));
        return;
    }
    if (!s.batch) s.batch = std::make_unique<SweepGroup>();
    s.batch->trees.push_back({doc, root});
    s.batch->nodes += nodes;
    s.batch->members.insert(s.batch->members.end(), members.begin(), members.end());
    s.batchRoots.insert(root);
    if (s.batch->trees.size() >= kBatchTrees) flushBatch();
}

// ---------------------------------------------------------------------------
// Budgeted slice & collection cycle
// ---------------------------------------------------------------------------

struct Deadline {
    std::chrono::steady_clock::time_point end;
    bool unlimited = false;
    bool over() const { return !unlimited && std::chrono::steady_clock::now() >= end; }
};

// The documents' new candidates, a newly wrapped document's existing detached
// trees, and the deferred trees now due.
void gather() {
    SweepState& s = sweep();
    for (dom::Document* doc : hostObservedDocuments()) {
        if (isParsedDocument(doc)) continue;
        if (!doc->detachTracking()) {
            doc->setDetachTracking(true);
            s.scratch.clear();
            doc->collectDetachedRoots(s.scratch);
            for (dom::Node* n : s.scratch) enqueue(doc, n);
            continue;
        }
        s.scratch.clear();
        doc->takeDetachCandidates(s.scratch);
        for (dom::Node* n : s.scratch) enqueue(doc, n);
    }
    s.scratchDocs.clear();
    takeNewParsedDocuments(s.scratchDocs);
    for (dom::Document* doc : s.scratchDocs) enqueue(doc, nullptr);
    if (s.clockMs < s.nextLaterScanMs || s.later.empty()) return;
    s.nextLaterScanMs = s.clockMs + kLaterScanMs;
    size_t kept = 0;
    for (size_t i = 0; i < s.later.size(); ++i) {
        const Deferred d = s.later[i];
        if (d.dueMs <= s.clockMs) {
            s.laterSet.erase(candidateKey(d.doc, d.node));
            enqueue(d.doc, d.node);
        } else {
            s.later[kept++] = d;
        }
    }
    s.later.resize(kept);
}

void processQueue(const Deadline& dl) {
    SweepState& s = sweep();
    while (s.head < s.queue.size()) {
        if (dl.over()) break;
        const Candidate c = s.queue[s.head++];
        examine(c.doc, c.node);
    }
    if (s.head == s.queue.size()) {
        s.queue.clear();
        s.head = 0;
    } else if (s.head > 4096 && s.head * 2 > s.queue.size()) {
        s.queue.erase(s.queue.begin(), s.queue.begin() + static_cast<std::ptrdiff_t>(s.head));
        s.head = 0;
    }
}

// Read back the groups a collection since the last look may have decided.
void checkGroups(bool always) {
    SweepState& s = sweep();
    const ev::RuntimeTelemetry tel = ev::getRuntimeTelemetry();
    if (!always && tel.gcCollections == s.seenCollections) return;
    s.seenCollections = tel.gcCollections;
    s.seenFull = tel.gcFullCollections;
    for (const auto& owned : s.groups) {
        SweepGroup* g = owned.get();
        if (g->pending != SweepGroup::Pending::None) continue;
        if (g->old && tel.gcFullCollections == g->fullSeen) continue;
        const Value k = derefGroup(g);
        s.keptDirty = true;
        if (ev::isUndefined(k)) {
            s.stats.treesFreed += g->trees.size();
            ++s.stats.groupsDied;
            g->pending = SweepGroup::Pending::Died;
            continue;
        }
        if (tel.gcFullCollections <= g->fullAtDemote) continue;
        if (!g->old) ++s.stats.groupsSurvived;
        if (g->trees.size() > 1) {
            g->pending = SweepGroup::Pending::Split;
            continue;
        }
        g->old = true;
        g->fullSeen = tel.gcFullCollections;
    }
}

// Take apart the groups a collection decided, as many as the slice has time
// for and at least one.
void endPending(const Deadline& dl) {
    SweepState& s = sweep();
    bool first = true;
    for (size_t i = s.groups.size(); i-- > 0;) {
        if (i >= s.groups.size()) continue;
        SweepGroup* g = s.groups[i].get();
        if (g->pending == SweepGroup::Pending::None) continue;
        if (!first && dl.over()) return;
        first = false;
        if (g->pending == SweepGroup::Pending::Died) {
            endGroup(g, GroupEnd::Died, nullptr);
            continue;
        }
        const Value k = derefGroup(g);
        s.keptDirty = true;
        if (ev::isUndefined(k)) {
            s.stats.treesFreed += g->trees.size();
            ++s.stats.groupsDied;
            endGroup(g, GroupEnd::Died, nullptr);
            continue;
        }
        restore(*g, k);
        endGroup(g, GroupEnd::Split, nullptr);
    }
}

// The slice's WeakRefs let go of their targets, so the next collection can
// decide them, and the groups made in it learn which full collection they
// wait for. Clearing the kept list is what the microtask checkpoint does; the
// frame seam calls the sweep just after one.
void finishSlice() {
    SweepState& s = sweep();
    if (s.keptDirty) {
        ev::clearKeptObjects();
        s.keptDirty = false;
    }
    if (s.fresh.empty()) return;
    // A marking cycle open now (host_gc.cpp) counts as a full collection at
    // its finish, but it kept what was live at its start, these groups'
    // arrays among them: the one that decides them is the next.
    const uint64_t full = ev::getRuntimeTelemetry().gcFullCollections + (ev::heapPressure().marking ? 1 : 0);
    for (SweepGroup* g : s.fresh) g->fullAtDemote = full;
    s.fresh.clear();
}

double oldestYoungMs() {
    double oldest = -1.0;
    for (const auto& g : sweep().groups) {
        if (g->old || g->pending != SweepGroup::Pending::None) continue;
        if (oldest < 0.0 || g->demotedAtMs < oldest) oldest = g->demotedAtMs;
    }
    return oldest;
}

void collectForSweep() {
    SweepState& s = sweep();
    const auto c0 = std::chrono::steady_clock::now();
    // Outside an eval, through the idle GC's door, so it counts this as the
    // idle spell's collection rather than making another one.
    if (isHostEvaluating()) ev::collectGarbage();
    else hostCollectGarbage();
    if (ev::finalizersPending()) ev::drainFinalizers();
    s.stats.lastCollectMs =
        std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - c0).count();
    ++s.stats.collections;
    if (hostGcLogEnabled())
        LOG_INFO("gc: DOM sweep collection in %.1f ms (quiet %.0f ms)", s.stats.lastCollectMs, s.quietMs);
}

}  // namespace

void hostDomSweepFrame(double dtMs) {
    using namespace sweep_detail;
    SweepState& s = sweep();
    if (s.running || !ensureIntrinsics()) return;
    s.running = true;
    const auto t0 = std::chrono::steady_clock::now();
    const double dt = dtMs > 0.0 ? dtMs : 16.67;
    s.clockMs += dt;
    const double budget =
        dt < kLongStepMs ? std::clamp(dt * kBudgetFraction, kMinBudgetMs, kMaxFrameBudgetMs)
                         : std::min(dt * kBudgetFraction, kMaxLongStepBudgetMs);
    Deadline dl{t0 + std::chrono::microseconds(static_cast<int64_t>(budget * 1000.0)), false};

    auto elapsedMs = [&] {
        return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
    };
    // The reaper frees the entries the last slice let go of; it gets half the
    // budget first and whatever is left last.
    if (ev::finalizersPending()) ev::drainFinalizers();
    hostReapNodeStates(budget * 0.5);
    gather();
    const size_t groupsBefore = s.groups.size();
    const bool hadWork = s.head < s.queue.size();
    checkGroups(false);
    endPending(dl);
    processQueue(dl);
    flushBatch();
    finishSlice();
    hostReapNodeStates(std::max(0.0, budget - elapsedMs()));

    const double oldest = oldestYoungMs();
    const double waited = oldest >= 0.0 ? s.clockMs - oldest : 0.0;
    // A frame that detached trees is not quiet either: an app with no rAF
    // that rebuilds its DOM from input or a timer (a view switch) would
    // otherwise collect in the very next frame, every time. The collection
    // waits for a second without any; an app that detaches every frame is
    // collected by the heap and the memory-pressure GC, as one with a rAF is.
    const bool quiet = !hadWork && s.groups.size() == groupsBefore && !ev::microtasksPending() &&
                       !hasPendingAnimationFrames() && !brokitHasWorkInFlight();
    s.quietMs = quiet ? s.quietMs + dt : 0.0;
    const bool quietDue = s.quietMs >= kQuietCollectMs && oldest > s.quietCollectAtMs;
    const bool busyDue = waited >= kBusyCollectMs && s.demotedNodes >= kBusyCollectNodes &&
                         s.clockMs - s.collectAtMs >= kBusyCollectMs;
    bool forced = false;
    if (oldest >= 0.0 && (quietDue || busyDue ||
                         (waited >= kForceCollectAfterMs && s.demotedNodes >= kForceCollectNodes) ||
                         waited >= kForceCollectAnywayMs)) {
        collectForSweep();
        s.quietCollectAtMs = s.clockMs;
        s.collectAtMs = s.clockMs;
        forced = true;
    }

    if (hadWork || forced || s.groups.size() != groupsBefore) {
        ++s.stats.passes;
        s.stats.lastPassMs = elapsedMs();
        s.stats.maxPassMs = std::max(s.stats.maxPassMs, s.stats.lastPassMs);
    }
    s.running = false;
}

void hostDomSweepNow() {
    using namespace sweep_detail;
    SweepState& s = sweep();
    if (s.running || !ensureIntrinsics()) return;
    s.running = true;
    const auto t0 = std::chrono::steady_clock::now();
    const Deadline all{t0, true};
    hostReapNodeStates();
    gather();
    for (dom::Document* doc : hostObservedDocuments()) {
        if (isParsedDocument(doc)) continue;
        s.scratch.clear();
        doc->collectDetachedRoots(s.scratch);
        for (dom::Node* n : s.scratch) enqueue(doc, n);
    }
    s.scratchDocs.clear();
    collectAllParsedDocuments(s.scratchDocs);
    for (dom::Document* doc : s.scratchDocs) enqueue(doc, nullptr);
    // Three rounds: a batch that lives is split, its trees are tested alone,
    // and what died in either is freed.
    for (int round = 0; round < 3; ++round) {
        processQueue(all);
        flushBatch();
        finishSlice();
        if (s.groups.empty()) break;
        collectForSweep();
        checkGroups(true);
        endPending(all);
    }
    processQueue(all);
    flushBatch();
    finishSlice();
    hostReapNodeStates();
    ++s.stats.passes;
    s.stats.lastPassMs =
        std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
    s.running = false;
}

DomSweepStats hostDomSweepStats() {
    using namespace sweep_detail;
    SweepState& s = sweep();
    DomSweepStats out = s.stats;
    s.stats.maxPassMs = 0.0;
    out.demotedTrees = s.demotedTrees;
    out.groups = s.groups.size();
    out.queued = s.queue.size() - s.head;
    std::unordered_set<const dom::Document*> counted;
    for (dom::Document* doc : hostObservedDocuments()) {
        if (counted.insert(doc).second) out.nodes += doc->ownedNodeCount();
    }
    s.scratchDocs.clear();
    collectAllParsedDocuments(s.scratchDocs);
    for (dom::Document* doc : s.scratchDocs) {
        if (counted.insert(doc).second) out.nodes += doc->ownedNodeCount();
    }
    out.processBytes = hostProcessPrivateBytes();
    return out;
}

}  // namespace bro::bronze_host
