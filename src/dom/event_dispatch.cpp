#include "dom/event_dispatch.h"
#include "dom/document.h"
#include "dom/element.h"
#include "dom/event_target.h"
#include "dom/event.h"
#include "dom/node_handle.h"
#include "dom/shadow_root.h"
#include "util/time.h"

#include <algorithm>
namespace bro::dom {

namespace {

constexpr int CAPTURING_PHASE = 1;
constexpr int AT_TARGET = 2;
constexpr int BUBBLING_PHASE = 3;

// One step of the event path: a handle to an element or a shadow root, and a
// handle to the retargeted target as a listener there sees it.
struct EventPathEntry {
    NodeHandle<Node> node;
    NodeHandle<Node> retargetedTarget;
};

bool isInsideShadowRoot(const Node* n, const ShadowRoot* sr) {
    while (n && n->parentNode()) n = n->parentNode();
    return n == sr;
}

// DOM "get the parent" from the target up: an assigned node's parent is its
// slot, a shadow root's its host (unless the event is not composed and
// started inside the root, where the path ends at the root).
std::vector<EventPathEntry> buildEventPath(Node* target, Document* doc, const Event& event,
                                           bool& stoppedAtShadowBoundary) {
    std::vector<EventPathEntry> path;
    Node* current = target;
    Node* effectiveTarget = target;
    stoppedAtShadowBoundary = false;

    while (current) {
        path.push_back({NodeHandle<Node>(doc, current), NodeHandle<Node>(doc, effectiveTarget)});
        if (auto* sr = dynamic_cast<ShadowRoot*>(current)) {
            if (!sr->host()) break;
            if (isInsideShadowRoot(effectiveTarget, sr)) {
                if (!event.composed()) {
                    stoppedAtShadowBoundary = true;
                    break;
                }
                effectiveTarget = sr->host();
            }
            current = sr->host();
            continue;
        }
        if (current->nodeType() != NodeType::Element) break;
        Node* parentNode = current->parentNode();
        if (parentNode && parentNode->nodeType() == NodeType::Element) {
            auto* parentElem = static_cast<Element*>(parentNode);
            if (parentElem->hasShadow()) {
                if (auto* sr = parentElem->shadowRoot()) {
                    if (auto* slot = sr->assignedSlot(current)) {
                        current = slot;
                        continue;
                    }
                }
            }
            current = parentElem;
            continue;
        }
        if (parentNode && dynamic_cast<ShadowRoot*>(parentNode)) {
            current = parentNode;
            continue;
        }
        break;
    }
    return path;
}

void setEventTarget(Event& event, Node* n) {
    if (auto* sr = dynamic_cast<ShadowRoot*>(n)) event.setTargetToRoot(sr);
    else event.setTarget(static_cast<Element*>(n));
}

void setEventCurrentTarget(Event& event, Node* n) {
    if (auto* sr = dynamic_cast<ShadowRoot*>(n)) event.setCurrentTargetToRoot(sr);
    else event.setCurrentTarget(static_cast<Element*>(n));
}

AttributeHandlerHook g_attributeHandlerHook = nullptr;

void invokeAttributeHandler(Element* el, Event& event, int phase) {
    if (!g_attributeHandlerHook || phase == CAPTURING_PHASE || el->attributes().empty()) return;
    const std::string& type = event.type();
    for (const auto& kv : el->attributes()) {
        const std::string& name = kv.first;
        if (name.size() == type.size() + 2 && name[0] == 'o' && name[1] == 'n' &&
            name.compare(2, std::string::npos, type) == 0) {
            g_attributeHandlerHook(el, event);
            return;
        }
    }
}

void invokeListeners(const NodeHandle<Node>& handle, NativeListenerList* listeners, Event& event, int phase) {
    if (!listeners || event.immediatePropagationStopped()) return;
    auto& list = *listeners;
    auto snapshot = list.snapshot(event.type());
    for (auto& entry : snapshot) {
        if (event.immediatePropagationStopped() || !handle.get()) break;
        if (!entry || entry->removed || !entry->cb) continue;
        const bool capture = entry->opts.capture;
        const bool runs = (phase == AT_TARGET) ||
                          (phase == CAPTURING_PHASE && capture) ||
                          (phase == BUBBLING_PHASE && !capture);
        if (!runs) continue;
        if (entry->opts.once) list.remove(ListenerHandle{entry->id});
        entry->cb(event);
    }
}

void invokeEntryListeners(const NodeHandle<Node>& handle, Event& event, int phase) {
    Node* node = handle.get();
    if (!node) return;
    if (auto* sr = dynamic_cast<ShadowRoot*>(node)) {
        invokeListeners(handle, sr->nativeListeners(), event, phase);
        return;
    }
    auto* el = static_cast<Element*>(node);
    invokeAttributeHandler(el, event, phase);
    el = static_cast<Element*>(handle.get());
    if (!el || event.immediatePropagationStopped()) return;
    invokeListeners(handle, el->nativeListeners(), event, phase);
}

void dispatchToWindow(Document* doc, Event& event, bool isCapture) {
    if (!doc || !Document::isLiveDocument(doc)) return;
    // The window is the outermost entry of the path: it is the current
    // target for its own listeners, in the phase the walk is in.
    event.setCurrentTargetToWindow();
    event.setEventPhase(isCapture ? CAPTURING_PHASE : BUBBLING_PHASE);
    auto snapshot = doc->windowListeners().snapshot(event.type());
    for (auto& entry : snapshot) {
        if (event.immediatePropagationStopped()) break;
        if (!Document::isLiveDocument(doc)) break;
        if (!entry || entry->removed || !entry->cb) continue;
        if (entry->opts.capture != isCapture) continue;
        if (entry->opts.once) doc->windowListeners().remove(ListenerHandle{entry->id});
        entry->cb(event);
    }
}

} // namespace

void setAttributeHandlerHook(AttributeHandlerHook hook) {
    g_attributeHandlerHook = hook;
}

namespace {

DispatchObserver g_observer;

// The path of each event being dispatched, innermost dispatch last (a
// listener may dispatch another event), for composedPath(). Handles, so a
// listener that removes a node on the path leaves it unresolvable rather than
// dangling.
struct DispatchRecord {
    const Event* event = nullptr;
    std::vector<NodeHandle<Node>> nodes;
    Document* document = nullptr;  // the path reaches it (and the window)
    bool window = false;
};

std::vector<DispatchRecord>& dispatchRecords() {
    static auto* records = new std::vector<DispatchRecord>();
    return *records;
}

// Pushes for the dispatch's duration, pops on the way out, a throw included.
struct DispatchRecordScope {
    explicit DispatchRecordScope(DispatchRecord record) { dispatchRecords().push_back(std::move(record)); }
    ~DispatchRecordScope() { dispatchRecords().pop_back(); }
    DispatchRecordScope(const DispatchRecordScope&) = delete;
    DispatchRecordScope& operator=(const DispatchRecordScope&) = delete;
};

// The closed shadow roots `n` sits inside, out to its document.
void closedRootsOf(Node* n, std::vector<const ShadowRoot*>& out) {
    while (n) {
        while (n->parentNode()) n = n->parentNode();
        auto* sr = dynamic_cast<ShadowRoot*>(n);
        if (!sr) return;
        if (sr->mode() == ShadowRoot::Mode::Closed) out.push_back(sr);
        n = sr->host();
    }
}

static bool isRootedInDocument(const Node* rootNode, const Document* doc) {
    if (!rootNode || !doc) return false;
    return rootNode == doc->documentElement();
}

void dispatchAlongPath(Node* target, Document* targetDoc, Event& event) {
    setEventTarget(event, target);
    bool stoppedAtShadowBoundary = false;
    auto path = buildEventPath(target, targetDoc, event, stoppedAtShadowBoundary);
    if (path.empty()) return;

    Node* rawOutermost = path.back().node.get();
    const bool connectedToWindow = !stoppedAtShadowBoundary && isRootedInDocument(rawOutermost, targetDoc);
    Document* doc = connectedToWindow ? targetDoc : nullptr;
    NodeHandle<Node> outermostHandle = path.back().retargetedTarget;

    DispatchRecord record;
    record.event = &event;
    record.nodes.reserve(path.size());
    for (const EventPathEntry& e : path) record.nodes.push_back(e.node);
    record.document = doc;
    record.window = doc != nullptr;
    DispatchRecordScope recordScope(std::move(record));

    auto dispatchStep = [&](const EventPathEntry& e, int phase) {
        Node* n = e.node.get();
        Node* rt = e.retargetedTarget.get();
        if (!n) return;
        setEventTarget(event, rt ? rt : n);
        setEventCurrentTarget(event, n);
        event.setEventPhase(phase);
        invokeEntryListeners(e.node, event, phase);
    };

    // 1. Capture phase: window -> root -> target (exclusive)
    if (!event.propagationStopped() && Document::isLiveDocument(doc)) {
        if (Node* om = outermostHandle.get()) {
            setEventTarget(event, om);
            dispatchToWindow(doc, event, /*isCapture=*/true);
        }
    }
    for (int i = static_cast<int>(path.size()) - 1; i > 0; --i) {
        if (event.propagationStopped()) break;
        dispatchStep(path[i], CAPTURING_PHASE);
    }

    // 2. At-target phase
    if (!event.propagationStopped()) {
        dispatchStep(path[0], AT_TARGET);
    }

    // 3. Bubble phase: target parent -> root -> window
    if (event.bubbles()) {
        for (size_t i = 1; i < path.size(); ++i) {
            if (event.propagationStopped()) break;
            dispatchStep(path[i], BUBBLING_PHASE);
        }
        if (!event.propagationStopped() && Document::isLiveDocument(doc)) {
            if (Node* om = outermostHandle.get()) {
                setEventTarget(event, om);
                dispatchToWindow(doc, event, /*isCapture=*/false);
            }
        }
    }

    // After the walk: keep retargeted outer target so closed shadow internals never leak.
    Node* postTarget = outermostHandle.get();
    if (postTarget) setEventTarget(event, postTarget);
    else event.setTarget(nullptr);
    event.setCurrentTarget(nullptr);
    event.setEventPhase(0);
}

}  // namespace

void setDispatchObserver(const DispatchObserver& observer) { g_observer = observer; }

void dispatchDomEvent(Element* target, Event& event) {
    if (!target) return;
    if (event.isTrusted() && event.type() == "change") target->setUserTouched(true);
    if (!event.isTrusted() || !g_observer.event) {
        dispatchAlongPath(target, target->document(), event);
        return;
    }
    const ElementHandle handle(target->document(), target);
    const double begin = util::currentTimeMs();
    dispatchAlongPath(target, target->document(), event);
    g_observer.event(handle, event, begin, util::currentTimeMs());
}

void dispatchDomEventAtRoot(ShadowRoot* root, Event& event) {
    if (!root || !root->host()) return;
    dispatchAlongPath(root, root->host()->document(), event);
}

void dispatchWindowEvent(Document* doc, Event& event) {
    if (!doc) return;
    // An event dispatched AT the window: the window is its target and its
    // current target, and every listener, capture or not, runs at-target.
    event.setTargetToWindow();
    event.setCurrentTargetToWindow();
    event.setEventPhase(AT_TARGET);
    DispatchRecord record;
    record.event = &event;
    record.window = true;
    DispatchRecordScope recordScope(std::move(record));
    auto& list = doc->windowListeners();
    auto snapshot = list.snapshot(event.type());
    for (auto& entry : snapshot) {
        if (event.immediatePropagationStopped()) break;
        if (!entry || entry->removed || !entry->cb) continue;
        if (entry->opts.once) list.remove(ListenerHandle{entry->id});
        entry->cb(event);
    }
    event.setCurrentTarget(nullptr);
    event.setEventPhase(0);
}

std::vector<Node*> composedPath(const Event& event, Document*& reachesDocument, bool& reachesWindow) {
    reachesDocument = nullptr;
    reachesWindow = false;
    std::vector<Node*> out;
    const auto& records = dispatchRecords();
    for (auto it = records.rbegin(); it != records.rend(); ++it) {
        if (it->event != &event) continue;
        // The current target's closed shadow trees are the ones it may see
        // into; a node in any other closed tree is hidden.
        std::vector<const ShadowRoot*> visible;
        Node* current = event.currentTargetRoot();
        if (!current) current = event.currentTarget();
        if (current) closedRootsOf(current, visible);
        std::vector<const ShadowRoot*> roots;
        for (const NodeHandle<Node>& h : it->nodes) {
            Node* n = h.get();
            if (!n) continue;
            roots.clear();
            closedRootsOf(n, roots);
            // A closed root counts as inside its own tree (closedRootsOf).
            bool hidden = false;
            for (const ShadowRoot* r : roots) {
                if (std::find(visible.begin(), visible.end(), r) == visible.end()) hidden = true;
            }
            if (!hidden) out.push_back(n);
        }
        reachesDocument = Document::isLiveDocument(it->document) ? it->document : nullptr;
        reachesWindow = it->window;
        break;
    }
    return out;
}

void advanceDocumentReadiness(Document* doc, const char* state) {
    if (!doc || doc->readyState() == state) return;
    doc->setReadyState(state);
    // The document's own listeners are held by its root element (the host's
    // `document` event target), so the event is dispatched there; it does
    // not bubble, so it reaches the window by no path.
    if (Element* root = doc->documentElement()) {
        Event change("readystatechange", /*bubbles=*/false, /*cancelable=*/false);
        dispatchDomEvent(root, change);
    }
}

void completeDocumentLoad(Document* doc) {
    if (!doc || doc->readyState() == "complete") return;
    auto note = [doc](const char* milestone) {
        if (g_observer.loading) g_observer.loading(doc, milestone);
    };
    note("domInteractive");
    advanceDocumentReadiness(doc, "interactive");
    note("domContentLoadedEventStart");
    if (Element* root = doc->documentElement()) {
        Event loaded("DOMContentLoaded", /*bubbles=*/true, /*cancelable=*/false);
        dispatchDomEvent(root, loaded);
    }
    note("domContentLoadedEventEnd");
    note("domComplete");
    advanceDocumentReadiness(doc, "complete");
    // `load` is fired at the window only: no listener on the document or an
    // element hears it, as on the web.
    Event load("load", /*bubbles=*/false, /*cancelable=*/false);
    note("loadEventStart");
    dispatchWindowEvent(doc, load);
    note("loadEventEnd");
}

} // namespace bro::dom
