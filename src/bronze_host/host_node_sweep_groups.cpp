// Group lifecycle, weak-link demotion/restoration, and touch promotion for
// the detached-tree sweep. host_node_sweep.h carries the design; this file
// owns the JS weak-link mechanics and the public touch/promote/forget surface.

#include "bronze_host/host_node_sweep_internal.h"
#include "bronze_host/host_context.h"
#include "bronze_host/host_document.h"

#include "dom/document.h"
#include "dom/node.h"

#include <algorithm>
#include <memory>
#include <unordered_set>
#include <vector>

namespace bro::bronze_host {

namespace sweep_detail {

namespace {

// ---------------------------------------------------------------------------
// The pieces of JavaScript the sweep calls
// ---------------------------------------------------------------------------

// Builtins only — Object.defineProperty, Symbol, WeakRef and its deref — so
// that no program code runs while the sweep moves roots. Leaked on purpose,
// like every process-lived Persistent in this layer.
struct Intrinsics {
    ev::Persistent defineProperty;
    ev::Persistent linkKey;
    ev::Persistent weakRefCtor;
    ev::Persistent deref;
    bool initialized = false;
    bool ok = false;
};

Intrinsics* intrinsics() {
    Intrinsics& js = hostContext().slot<Intrinsics>(HostSlot::NodeSweep);
    if (js.initialized) return js.ok ? &js : nullptr;
    js.initialized = true;
    ev::GlobalValue object = ev::globalValue("Object");
    if (!object.found || !ev::isObject(object.value)) return nullptr;
    js.defineProperty.set(ev::getProperty(object.value, "defineProperty"));
    ev::GlobalValue symbol = ev::globalValue("Symbol");
    if (!symbol.found || !ev::isFunction(symbol.value)) return nullptr;
    ev::Persistent symbolFn(symbol.value);
    ev::Persistent desc(ev::fromUtf8("bro.detachedGroup"));
    const Value descArg = desc.get();
    ev::CallResult sym = ev::call(symbolFn.get(), ev::undefined(), std::span<const Value>(&descArg, 1));
    if (sym.thrown) return nullptr;
    js.linkKey.set(sym.value);
    ev::GlobalValue weakRef = ev::globalValue("WeakRef");
    if (!weakRef.found || !ev::isFunction(weakRef.value)) return nullptr;
    js.weakRefCtor.set(weakRef.value);
    ev::Persistent proto(ev::getProperty(js.weakRefCtor.get(), "prototype"));
    js.deref.set(ev::getProperty(proto.get(), "deref"));
    if (!ev::isFunction(js.defineProperty.get()) || !ev::isFunction(js.deref.get()))
        return nullptr;
    js.ok = true;
    return &js;
}

bool defineLink(Value obj, Value desc) {
    Intrinsics* js = intrinsics();
    ev::Persistent target(obj);
    ev::Persistent d(desc);
    const Value args[3] = {target.get(), js->linkKey.get(), d.get()};
    ev::CallResult r = ev::call(js->defineProperty.get(), ev::undefined(), args);
    return !r.thrown;
}

dom::Node* topOf(dom::Node* n) {
    while (n->parentNode()) n = n->parentNode();
    return n;
}

void addGroup(std::unique_ptr<SweepGroup> g) {
    SweepState& s = sweep();
    g->index = s.groups.size();
    s.demotedTrees += g->trees.size();
    s.demotedNodes += g->nodes;
    s.fresh.push_back(g.get());
    s.groups.push_back(std::move(g));
}

std::unique_ptr<SweepGroup> removeGroup(SweepGroup* g) {
    SweepState& s = sweep();
    const size_t i = g->index;
    std::unique_ptr<SweepGroup> owned = std::move(s.groups[i]);
    if (i + 1 != s.groups.size()) {
        s.groups[i] = std::move(s.groups.back());
        s.groups[i]->index = i;
    }
    s.groups.pop_back();
    s.demotedTrees -= owned->trees.size();
    s.demotedNodes -= owned->nodes;
    s.fresh.erase(std::remove(s.fresh.begin(), s.fresh.end(), g), s.fresh.end());
    return owned;
}

// Move the trees' wrappers and listener roots into a new array, link every
// wrapper to it, and make the WeakRef. False, with nothing moved and the array
// emptied, when a link cannot be made (a frozen wrapper).
bool demote(SweepGroup& g) {
    Intrinsics* js = intrinsics();
    if (!js) return false;
    ev::Persistent k(ev::makeArray(0));
    ev::Persistent desc(ev::createObject());
    desc.set(ev::setProperty(desc.get(), "value", k.get()));
    desc.set(ev::setProperty(desc.get(), "writable", ev::fromBool(true)));
    desc.set(ev::setProperty(desc.get(), "configurable", ev::fromBool(true)));

    for (uint32_t m = 0; m < g.members.size(); ++m) g.slots.push_back({&g.members[m]->jsObj, m});
    for (uint32_t m = 0; m < g.members.size(); ++m) {
        HostNodeState* st = g.members[m];
        for (ev::Persistent* p : {&st->styleObj, &st->classListObj, &st->datasetObj,
                                  &st->childNodesObj, &st->childrenObj, &st->membersObj}) {
            if (!ev::isUndefined(p->get())) g.slots.push_back({p, m});
        }
        forEachListenerRef(st->node, [&](const std::shared_ptr<ListenerRef>& ref) {
            if (!ref) return;
            g.refs.push_back(ref);
            g.slots.push_back({&ref->fn, m});
            g.slots.push_back({&ref->self, m});
        });
    }
    for (dom::Document* doc : g.docs) {
        ev::Persistent* ds = hostDocumentWrapperSlot(doc);
        if (ds && !ev::isUndefined(ds->get())) g.docSlots.push_back({ds, doc});
        forEachDocumentListenerRef(doc, [&](const std::shared_ptr<ListenerRef>& ref) {
            if (!ref) return;
            g.refs.push_back(ref);
            g.docSlots.push_back({&ref->fn, doc, false});
            g.docSlots.push_back({&ref->self, doc, false});
        });
    }
    uint32_t i = 0;
    for (const SweepGroup::Slot& slot : g.slots) k.set(ev::setElement(k.get(), i++, slot.p->get()));
    for (const SweepGroup::DocSlot& ds : g.docSlots) k.set(ev::setElement(k.get(), i++, ds.p->get()));
    bool ok = true;
    for (HostNodeState* st : g.members) {
        if (!defineLink(st->jsObj.get(), desc.get())) {
            ok = false;
            break;
        }
    }
    if (ok) {
        for (const SweepGroup::DocSlot& ds : g.docSlots) {
            if (ds.link && !defineLink(ds.p->get(), desc.get())) {
                ok = false;
                break;
            }
        }
    }
    if (ok) {
        const Value kArg = k.get();
        ev::CallResult made = ev::construct(js->weakRefCtor.get(), std::span<const Value>(&kArg, 1));
        if (made.thrown) ok = false;
        else g.weak.set(made.value);
    }
    if (!ok) {
        const uint32_t total = static_cast<uint32_t>(g.slots.size() + g.docSlots.size());
        for (uint32_t j = 0; j < total; ++j) k.set(ev::setElement(k.get(), j, ev::undefined()));
        g.slots.clear();
        g.docSlots.clear();
        g.refs.clear();
        return false;
    }
    for (const SweepGroup::Slot& slot : g.slots) slot.p->set(ev::undefined());
    for (const SweepGroup::DocSlot& ds : g.docSlots) ds.p->set(ev::undefined());
    for (HostNodeState* st : g.members) {
        st->sweepGroup = &g;
        retainNodeState(st);
    }
    for (dom::Document* doc : g.docs) setParsedDocumentSweepGroup(doc, &g);
    g.demotedAtMs = sweep().clockMs;
    sweep().keptDirty = true;
    return true;
}

// A group that could not be demoted: its trees are looked at again alone.
void demoteFailed(SweepGroup& g) {
    for (HostNodeState* st : g.members) st->sweepAlone = true;
    for (dom::Document* d : g.docs) setParsedDocumentSweepAlone(d, true);
    for (const SweepGroup::Tree& t : g.trees) {
        if (g.trees.size() > 1) enqueue(t.doc, t.root);
        else defer(t.doc, t.root);
    }
}

}  // namespace

SweepState& sweep() {
    static SweepState* s = new SweepState();
    return *s;
}

bool ensureIntrinsics() {
    return intrinsics() != nullptr;
}

// The group array, or undefined once it has been collected.
Value derefGroup(SweepGroup* g) {
    Intrinsics* js = intrinsics();
    ev::CallResult got = ev::call(js->deref.get(), g->weak.get(), {});
    return got.thrown ? ev::undefined() : got.value;
}

const void* candidateKey(const dom::Document* doc, const dom::Node* node) {
    return node ? static_cast<const void*>(node) : static_cast<const void*>(doc);
}

void enqueue(dom::Document* doc, dom::Node* node) {
    if (doc) sweep().queue.push_back({doc, node});
}

void defer(dom::Document* doc, dom::Node* node) {
    SweepState& s = sweep();
    if (!doc || !s.laterSet.insert(candidateKey(doc, node)).second) return;
    s.later.push_back({doc, node, s.clockMs + kDeferMs});
}

// Everything back from the array, which is left empty so a link that outlives
// this group holds nothing.
void restore(SweepGroup& g, Value kIn) {
    ev::Persistent k(kIn);
    for (uint32_t i = 0; i < g.slots.size(); ++i) {
        const SweepGroup::Slot& slot = g.slots[i];
        if (g.members[slot.member]->node) slot.p->set(ev::getElement(k.get(), i));
        k.set(ev::setElement(k.get(), i, ev::undefined()));
    }
    const uint32_t base = static_cast<uint32_t>(g.slots.size());
    for (uint32_t j = 0; j < g.docSlots.size(); ++j) {
        const SweepGroup::DocSlot& ds = g.docSlots[j];
        if (ds.doc && ds.p && dom::Document::isLiveDocument(ds.doc)) {
            ds.p->set(ev::getElement(k.get(), base + j));
        }
        k.set(ev::setElement(k.get(), base + j, ev::undefined()));
    }
}

// Take a group apart after it died, was split, or was touched. Every tree its
// members now sit in is looked at again: a node may have been moved out of a
// demoted tree, or a wrapped node moved in, while it waited.
void endGroup(SweepGroup* g, GroupEnd how, const dom::Node* touched,
              const dom::Document* touchedDocIn) {
    std::unique_ptr<SweepGroup> owned = removeGroup(g);
    std::unordered_set<const dom::Node*> seen;
    std::unordered_set<const dom::Document*> seenDocs;
    const dom::Document* touchedDoc = touchedDocIn;
    if (!touchedDoc && touched && isParsedDocument(touched->document())) {
        touchedDoc = touched->document();
    }
    const dom::Node* touchedTop =
        (touched && !touchedDoc) ? topOf(const_cast<dom::Node*>(touched)) : nullptr;
    auto requeue = [&](dom::Node* top) {
        if (!seen.insert(top).second) return;
        if (top == touchedTop) defer(top->document(), top);
        else enqueue(top->document(), top);
    };
    auto requeueDoc = [&](dom::Document* d) {
        if (!seenDocs.insert(d).second) return;
        if (d == touchedDoc) defer(d, nullptr);
        else enqueue(d, nullptr);
    };
    for (dom::Document* d : owned->docs) setParsedDocumentSweepGroup(d, nullptr);
    for (HostNodeState* st : owned->members) {
        if (!st->node) continue;
        dom::Document* d = st->node->document();
        if (isParsedDocument(d)) {
            if (how == GroupEnd::Split || d == touchedDoc) setParsedDocumentSweepAlone(d, true);
            requeueDoc(d);
            continue;
        }
        dom::Node* top = topOf(st->node);
        if (how == GroupEnd::Split || top == touchedTop) st->sweepAlone = true;
        requeue(top);
    }
    for (const SweepGroup::Tree& t : owned->trees) {
        if (!dom::Document::isLiveDocument(t.doc)) continue;
        if (!t.root) {
            if (isParsedDocument(t.doc)) {
                if (how == GroupEnd::Split || t.doc == touchedDoc)
                    setParsedDocumentSweepAlone(t.doc, true);
                requeueDoc(t.doc);
            }
        } else if (t.doc->ownsNode(t.root)) {
            requeue(topOf(t.root));
        }
    }
    for (HostNodeState* st : owned->members) {
        st->sweepGroup = nullptr;
        if (how == GroupEnd::Died) {
            st->pinned = false;
            hostForgetNodeState(st);
        }
        releaseNodeStateRef(st);
    }
    if (how == GroupEnd::Died) {
        for (const auto& ref : owned->refs) {
            ref->fn.set(ev::undefined());
            ref->self.set(ev::undefined());
        }
    }
    owned->weak.set(ev::undefined());
}

void demoteOrDefer(std::unique_ptr<SweepGroup> g) {
    if (demote(*g)) addGroup(std::move(g));
    else demoteFailed(*g);
}

void flushBatch() {
    SweepState& s = sweep();
    s.batchRoots.clear();
    if (!s.batch || s.batch->trees.empty()) return;
    demoteOrDefer(std::move(s.batch));
    s.batch.reset();
}

}  // namespace sweep_detail

void hostSweepPromote(HostNodeState* st) {
    using namespace sweep_detail;
    SweepGroup* g = st ? st->sweepGroup : nullptr;
    if (!g) return;
    SweepState& s = sweep();
    if (g->pending == SweepGroup::Pending::Died) {
        endGroup(g, GroupEnd::Died, nullptr);
        return;
    }
    const Value k = derefGroup(g);
    s.keptDirty = true;
    if (ev::isUndefined(k)) {
        s.stats.treesFreed += g->trees.size();
        ++s.stats.groupsDied;
        endGroup(g, GroupEnd::Died, nullptr);
        return;
    }
    const dom::Node* touched = st->node;
    restore(*g, k);
    ++s.stats.groupsPromoted;
    endGroup(g, GroupEnd::Touched, touched);
}

void hostSweepTouchNode(const dom::Node* node) {
    hostSweepTouch(hostNodeStateIfAny(node));
}

void hostSweepPromoteDocument(dom::Document* doc) {
    using namespace sweep_detail;
    SweepGroup* g = parsedDocumentSweepGroup(doc);
    if (!g) return;
    SweepState& s = sweep();
    if (g->pending == SweepGroup::Pending::Died) {
        endGroup(g, GroupEnd::Died, nullptr, doc);
        return;
    }
    const Value k = derefGroup(g);
    s.keptDirty = true;
    if (ev::isUndefined(k)) {
        s.stats.treesFreed += g->trees.size();
        ++s.stats.groupsDied;
        endGroup(g, GroupEnd::Died, nullptr, doc);
        return;
    }
    restore(*g, k);
    ++s.stats.groupsPromoted;
    endGroup(g, GroupEnd::Touched, nullptr, doc);
}

void hostSweepTouchDocument(dom::Document* doc) {
    if (doc && parsedDocumentSweepGroup(doc)) hostSweepPromoteDocument(doc);
}

void hostSweepForgetDocument(dom::Document* doc) {
    using namespace sweep_detail;
    if (!doc) return;
    SweepState& s = sweep();
    s.laterSet.erase(candidateKey(doc, nullptr));
    s.batchRoots.erase(candidateKey(doc, nullptr));
    if (SweepGroup* g = parsedDocumentSweepGroup(doc)) {
        setParsedDocumentSweepGroup(doc, nullptr);
        for (auto& ds : g->docSlots) {
            if (ds.doc == doc) {
                ds.doc = nullptr;
                ds.p = nullptr;
            }
        }
        g->docs.erase(std::remove(g->docs.begin(), g->docs.end(), doc), g->docs.end());
        const size_t beforeTrees = g->trees.size();
        g->trees.erase(std::remove_if(g->trees.begin(), g->trees.end(),
                                      [doc](const SweepGroup::Tree& t) { return t.doc == doc; }),
                       g->trees.end());
        const size_t removedTrees = beforeTrees - g->trees.size();
        s.demotedTrees = (s.demotedTrees > removedTrees) ? (s.demotedTrees - removedTrees) : 0;
    }
    if (s.batch) {
        for (auto& ds : s.batch->docSlots) {
            if (ds.doc == doc) {
                ds.doc = nullptr;
                ds.p = nullptr;
            }
        }
        s.batch->docs.erase(std::remove(s.batch->docs.begin(), s.batch->docs.end(), doc),
                            s.batch->docs.end());
        s.batch->trees.erase(
            std::remove_if(s.batch->trees.begin(), s.batch->trees.end(),
                           [doc](const SweepGroup::Tree& t) { return t.doc == doc; }),
            s.batch->trees.end());
    }
}

}  // namespace bro::bronze_host
