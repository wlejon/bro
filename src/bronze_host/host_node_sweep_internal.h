#pragma once

// Shared state and group-lifecycle helpers for the detached-tree sweep
// (host_node_sweep.cpp and host_node_sweep_groups.cpp).

#include "bronze_host/host_node_sweep.h"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <unordered_set>
#include <vector>

namespace bro::dom {
class Document;
class Node;
}  // namespace bro::dom

namespace bro::bronze_host {

// One demotion: the trees whose wrappers moved into a group array, the entries
// and Persistents they moved out of (in array order), and the WeakRef the
// array is read back through. Each member is retained (jsRefs) while it is
// here, so the Persistent pointers stay valid; a member whose node was freed
// meanwhile is skipped on the way back.
struct SweepGroup {
    struct Tree {
        dom::Document* doc = nullptr;
        dom::Node* root = nullptr;
    };
    struct Slot {
        ev::Persistent* p = nullptr;
        uint32_t member = 0;
    };
    struct DocSlot {
        ev::Persistent* p = nullptr;
        dom::Document* doc = nullptr;
        // The document's wrapper, which the group is linked to; false for
        // what only goes with it (its listeners).
        bool link = true;
    };
    std::vector<Tree> trees;
    std::vector<dom::Document*> docs;
    std::vector<HostNodeState*> members;
    std::vector<Slot> slots;
    std::vector<DocSlot> docSlots;
    std::vector<std::shared_ptr<ListenerRef>> refs;
    ev::Persistent weak;
    uint64_t fullAtDemote = 0;
    uint64_t fullSeen = 0;
    double demotedAtMs = 0.0;
    // Lived through a full collection: only a later full one can kill it.
    bool old = false;
    // Decided by a collection, taken apart in a later slice's budget.
    enum class Pending : uint8_t { None, Died, Split } pending = Pending::None;
    size_t nodes = 0;
    size_t index = 0;
};

namespace sweep_detail {

// A tree something native holds, or one a touch just brought back, is looked
// at again after this long rather than on every frame.
constexpr double kDeferMs = 2000.0;

struct Candidate {
    dom::Document* doc = nullptr;
    dom::Node* node = nullptr;
};

struct Deferred {
    dom::Document* doc = nullptr;
    dom::Node* node = nullptr;
    double dueMs = 0.0;
};

struct SweepState {
    std::vector<Candidate> queue;
    size_t head = 0;
    std::vector<Deferred> later;
    std::unordered_set<const void*> laterSet;
    double nextLaterScanMs = 0.0;
    std::vector<std::unique_ptr<SweepGroup>> groups;
    // Made this slice, stamped with the collection count once the slice has
    // let go of its WeakRefs' targets.
    std::vector<SweepGroup*> fresh;
    std::unique_ptr<SweepGroup> batch;
    std::unordered_set<const void*> batchRoots;
    std::vector<dom::Node*> scratch;
    std::vector<dom::Document*> scratchDocs;
    size_t demotedTrees = 0;
    size_t demotedNodes = 0;
    double clockMs = 0.0;
    double quietMs = 0.0;
    double quietCollectAtMs = -1.0;
    double collectAtMs = -1e9;  // the sweep's last collection of its own
    uint64_t seenCollections = 0;
    uint64_t seenFull = 0;
    // A WeakRef was made or read since the kept list was last cleared.
    bool keptDirty = false;
    bool running = false;
    DomSweepStats stats;
};

enum class GroupEnd { Died, Split, Touched };

SweepState& sweep();
bool ensureIntrinsics();
Value derefGroup(SweepGroup* g);

const void* candidateKey(const dom::Document* doc, const dom::Node* node);
void enqueue(dom::Document* doc, dom::Node* node);
void defer(dom::Document* doc, dom::Node* node);

void restore(SweepGroup& g, Value kIn);
void endGroup(SweepGroup* g, GroupEnd how, const dom::Node* touched,
              const dom::Document* touchedDocIn = nullptr);
void demoteOrDefer(std::unique_ptr<SweepGroup> g);
void flushBatch();

}  // namespace sweep_detail

}  // namespace bro::bronze_host
