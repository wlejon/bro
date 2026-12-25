#include "dom/event_dispatch.h"
#include "dom/document.h"
#include "dom/element.h"
#include "dom/event_target.h"
#include "dom/event.h"
#include "dom/node_handle.h"
#include "dom/scroll_controls.h"
#include "dom/shadow_root.h"
#include "dom/svg_animation.h"
#include "util/time.h"

#include <algorithm>
namespace bro::dom {

namespace {

constexpr int CAPTURING_PHASE = 1;
constexpr int AT_TARGET = 2;
constexpr int BUBBLING_PHASE = 3;

// One step of the event path: a node, and the target and related target as a
// listener there sees them (retargeted to its tree).
struct EventPathEntry {
    NodeHandle<Node> node;
    NodeHandle<Node> target;
    NodeHandle<Node> related;
    bool atTarget = false;  // the target itself, or the host it was retargeted to
    // As the tree was when the path was built.
    bool inShadow = false;      // in a shadow tree
    bool closedRoot = false;    // a closed shadow root
    bool closedSlot = false;    // a slot of a closed tree, reached from what it was assigned
};

struct EventPath {
    std::vector<EventPathEntry> nodes;
    Document* document = nullptr;  // the path goes on to it
    bool window = false;           // and from there to its window
};

ShadowRoot* asShadowRoot(Node* n) {
    return n && n->nodeType() == NodeType::DocumentFragment ? dynamic_cast<ShadowRoot*>(n) : nullptr;
}

Node* rootOf(Node* n) {
    while (n && n->parentNode()) n = n->parentNode();
    return n;
}

// What the shadow tree `n` is in belongs to: its host, or the element a
// ::scroll-marker is for (dom/scroll_controls.h).
Element* hostOf(ShadowRoot* root, Node* n) {
    return root->options().beside ? scrollControlOwner(n) : root->host();
}

// DOM "retarget" `a` against `b` (null: against something outside every
// tree): out of each shadow tree `b` is not in too.
Node* retarget(Node* a, Node* b) {
    while (a) {
        ShadowRoot* sr = asShadowRoot(rootOf(a));
        if (!sr) return a;
        for (Node* n = b; n;) {
            ShadowRoot* bRoot = asShadowRoot(rootOf(n));
            if (bRoot == sr) return a;
            n = bRoot ? bRoot->host() : nullptr;
        }
        a = hostOf(sr, a);
    }
    return a;
}

// DOM "get the parent" from the target up: an assigned node's parent is its
// slot, a shadow root's its host (unless the event is not composed and
// started inside the root, where the path ends at the root). The path ends
// where the target, retargeted, would be the related target.
void buildPathNodes(Node* target, Event& event, EventPath& path, bool& shadows) {
    Document* doc = target->document();
    Node* const relatedRaw = event.relatedNode();
    Node* related = relatedRaw ? retarget(relatedRaw, target) : nullptr;
    Node* current = target;
    Node* seen = target;
    bool atTarget = true;
    for (;;) {
        path.nodes.push_back({NodeHandle<Node>(doc, current), NodeHandle<Node>(doc, seen),
                              NodeHandle<Node>(related ? related->document() : nullptr, related), atTarget});
        atTarget = false;
        if (ShadowRoot* sr = asShadowRoot(current)) {
            shadows = true;
            path.nodes.back().closedRoot = sr->mode() == ShadowRoot::Mode::Closed;
            Element* host = hostOf(sr, seen);
            if (!host) return;
            const bool leavesTargetTree = rootOf(seen) == sr;
            if (leavesTargetTree && !event.composed()) return;
            if (relatedRaw) related = retarget(relatedRaw, host);
            if (leavesTargetTree) {
                if (relatedRaw && related == host) return;
                seen = host;
                atTarget = true;
            }
            current = host;
            continue;
        }
        Node* parent = current->parentNode();
        if (!parent) break;
        if (parent->nodeType() == NodeType::Element) {
            auto* parentElem = static_cast<Element*>(parent);
            if (parentElem->hasShadow() && parentElem->shadowRoot()) {
                if (Element* slot = parentElem->shadowRoot()->assignedSlot(current)) {
                    current = slot;
                    if (relatedRaw) related = retarget(relatedRaw, current);
                    continue;
                }
            }
        }
        current = parent;
    }
    if (!doc || (current != doc->documentElement() && !doc->isTopLevel(current))) return;
    path.document = doc;
    // A document's load is its window's too, and is fired there: one from
    // inside the tree (an image's) stops at the document.
    path.window = doc->hasWindow() && event.type() != "load";
}

void buildEventPath(Node* target, Event& event, EventPath& path) {
    bool shadows = false;
    buildPathNodes(target, event, path, shadows);
    if (!shadows) return;
    for (size_t i = 0; i < path.nodes.size(); ++i) {
        EventPathEntry& e = path.nodes[i];
        Node* n = e.node.get();
        const ShadowRoot* root = asShadowRoot(rootOf(n));
        e.inShadow = root != nullptr;
        // Out of the light tree into a slot: the entry before is no child of it.
        if (i > 0 && root && root->mode() == ShadowRoot::Mode::Closed && ShadowRoot::isSlot(n))
            e.closedSlot = path.nodes[i - 1].node.get()->parentNode() != n;
    }
}

void setEventTarget(Event& event, Node* n) {
    if (!n) event.setTarget(nullptr);
    else if (n->nodeType() == NodeType::Element) event.setTarget(static_cast<Element*>(n));
    else if (ShadowRoot* sr = asShadowRoot(n)) event.setTargetToRoot(sr);
    else event.setTargetToNode(n);
}

void setEventCurrentTarget(Event& event, Node* n) {
    if (!n) event.setCurrentTarget(nullptr);
    else if (n->nodeType() == NodeType::Element) event.setCurrentTarget(static_cast<Element*>(n));
    else if (ShadowRoot* sr = asShadowRoot(n)) event.setCurrentTargetToRoot(sr);
    else event.setCurrentTargetToNode(n);
}

AttributeHandlerHook g_attributeHandlerHook = nullptr;

// The types a <body>'s event handlers of are the window's (HTML "Window-
// reflecting body element event handler set", and WindowEventHandlers).
bool isWindowReflectingType(const std::string& type) {
    for (const char* t : {"blur", "error", "focus", "load", "resize", "scroll", "afterprint", "beforeprint",
                          "beforeunload", "hashchange", "languagechange", "message", "messageerror", "offline",
                          "online", "pagehide", "pageshow", "popstate", "rejectionhandled", "storage",
                          "unhandledrejection", "unload"}) {
        if (type == t) return true;
    }
    return false;
}

void invokeAttributeHandler(Element* el, Event& event) {
    if (!g_attributeHandlerHook || el->attributes().empty()) return;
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

// The list's listeners of the event's type and `capture`, those present now;
// `alive` answers whether the list still is.
template <typename Alive>
void invokeListeners(NativeListenerList& list, Event& event, bool capture, Alive&& alive) {
    if (!list.hasType(event.type())) return;
    const auto snapshot = list.snapshot(event.type());
    for (const auto& entry : snapshot) {
        if (event.immediatePropagationStopped() || !alive()) break;
        if (!entry || entry->removed || !entry->cb || entry->opts.capture != capture) continue;
        if (entry->opts.once) list.remove(ListenerHandle{entry->id});
        if (entry->opts.passive) event.setInPassiveListener(true);
        entry->cb(event);
        event.setInPassiveListener(false);
    }
}

void invokeNodeListeners(const NodeHandle<Node>& handle, Event& event, bool capture) {
    Node* node = handle.get();
    if (!node) return;
    const auto alive = [&handle] { return handle.get() != nullptr; };
    if (node->nodeType() == NodeType::Element) {
        auto* el = static_cast<Element*>(node);
        if (!capture) {
            const bool windows = el->tagName() == "BODY" && isWindowReflectingType(event.type());
            if (!windows) invokeAttributeHandler(el, event);
            el = static_cast<Element*>(handle.get());
            if (!el || event.immediatePropagationStopped()) return;
        }
        if (NativeListenerList* list = el->nativeListeners()) invokeListeners(*list, event, capture, alive);
        return;
    }
    if (ShadowRoot* sr = asShadowRoot(node)) {
        if (NativeListenerList* list = sr->nativeListeners()) invokeListeners(*list, event, capture, alive);
        return;
    }
    if (NativeListenerList* list = nodeListeners(node)) invokeListeners(*list, event, capture, alive);
}

void invokeWindowListeners(Document* doc, Event& event, bool capture) {
    if (!capture) {
        // `<body onload="...">` is the window's handler.
        if (Element* body = doc->body(); body && isWindowReflectingType(event.type()))
            invokeAttributeHandler(body, event);
        if (!Document::isLiveDocument(doc) || event.immediatePropagationStopped()) return;
    }
    invokeListeners(doc->windowListeners(), event, capture, [doc] { return Document::isLiveDocument(doc); });
}

DispatchObserver g_observer;

// The path of each event being dispatched, innermost dispatch last (a
// listener may dispatch another event), for composedPath(). Handles, so a
// listener that removes a node on the path leaves it unresolvable rather than
// dangling.
struct DispatchRecord {
    const Event* event = nullptr;
    const EventPath* path = nullptr;
};

std::vector<DispatchRecord>& dispatchRecords() {
    static auto* records = new std::vector<DispatchRecord>();
    return *records;
}

// Pushes for the dispatch's duration, pops on the way out, a throw included.
struct DispatchRecordScope {
    explicit DispatchRecordScope(DispatchRecord record) { dispatchRecords().push_back(record); }
    ~DispatchRecordScope() { dispatchRecords().pop_back(); }
    DispatchRecordScope(const DispatchRecordScope&) = delete;
    DispatchRecordScope& operator=(const DispatchRecordScope&) = delete;
};

// What every dispatch ends with: no current target, no phase, the stop flags
// down, and the script layer's object let go of.
void endDispatch(Event& event) {
    event.setCurrentTarget(nullptr);
    event.setEventPhase(0);
    event.clearPropagationStop();
    if (const std::shared_ptr<EventHostObject> host = event.takeHostObject()) host->dispatchEnded(event);
}

void runPath(const EventPath& path, Event& event) {
    const auto atNode = [&event](const EventPathEntry& e, int phase, bool capture) {
        Node* n = e.node.get();
        if (!n) return;
        setEventTarget(event, e.target.get());
        event.setRelatedNode(e.related.get());
        setEventCurrentTarget(event, n);
        event.setCurrentTargetInShadowTree(e.inShadow);
        event.setEventPhase(phase);
        invokeNodeListeners(e.node, event, capture);
    };
    // The document and the window see what the outermost node does.
    const auto beyond = [&](bool toWindow, int phase, bool capture) {
        if (!Document::isLiveDocument(path.document)) return;
        setEventTarget(event, path.nodes.back().target.get());
        event.setRelatedNode(path.nodes.back().related.get());
        event.setEventPhase(phase);
        if (toWindow) {
            event.setCurrentTargetToWindow();
            invokeWindowListeners(path.document, event, capture);
        } else {
            event.setCurrentTargetToDocument(path.document);
            invokeListeners(path.document->documentListeners(), event, capture,
                            [doc = path.document] { return Document::isLiveDocument(doc); });
        }
    };

    if (path.window && !event.propagationStopped()) beyond(true, CAPTURING_PHASE, true);
    if (path.document && !event.propagationStopped()) beyond(false, CAPTURING_PHASE, true);
    for (size_t i = path.nodes.size(); i-- > 0 && !event.propagationStopped();) {
        atNode(path.nodes[i], path.nodes[i].atTarget ? AT_TARGET : CAPTURING_PHASE, true);
    }
    for (size_t i = 0; i < path.nodes.size() && !event.propagationStopped(); ++i) {
        if (path.nodes[i].atTarget) atNode(path.nodes[i], AT_TARGET, false);
        else if (event.bubbles()) atNode(path.nodes[i], BUBBLING_PHASE, false);
    }
    if (!event.bubbles()) return;
    if (path.document && !event.propagationStopped()) beyond(false, BUBBLING_PHASE, false);
    if (path.window && !event.propagationStopped()) beyond(true, BUBBLING_PHASE, false);
}

bool inShadowTree(Node* n) { return n && asShadowRoot(rootOf(n)); }

void dispatchAlongPath(Node* target, Event& event) {
    Node* const relatedRaw = event.relatedNode();
    // An event between two nodes of one shadow tree is no event outside it.
    if (relatedRaw && relatedRaw != target && !event.relatedIsSource() && retarget(relatedRaw, target) == target) {
        event.setTarget(nullptr);
        event.setRelatedNode(nullptr);
        event.setTargetsCleared(true);
        endDispatch(event);
        return;
    }
    EventPath path;
    path.nodes.reserve(16);
    buildEventPath(target, event, path);
    const EventPathEntry& outermost = path.nodes.back();
    // Decided before a listener can move the target.
    const bool clearTargets = inShadowTree(outermost.target.get()) ||
                              (!event.relatedIsSource() && inShadowTree(outermost.related.get()));
    NodeHandle<Node> source;
    if (event.relatedIsSource())
        if (Node* outside = retarget(relatedRaw, nullptr)) source.assign(outside->document(), outside);
    {
        DispatchRecordScope recordScope({&event, &path});
        runPath(path, event);
    }
    // What the event keeps is what its outermost listener saw, and nothing
    // when that is inside a shadow tree.
    setEventTarget(event, clearTargets ? nullptr : outermost.target.get());
    event.setRelatedNode(event.relatedIsSource() ? source.get() : clearTargets ? nullptr : outermost.related.get());
    event.setTargetsCleared(clearTargets);
    endDispatch(event);
}

}  // namespace

Node* retargetNode(Node* node, Node* against) { return retarget(node, against); }

void setAttributeHandlerHook(AttributeHandlerHook hook) {
    g_attributeHandlerHook = hook;
}

void setDispatchObserver(const DispatchObserver& observer) { g_observer = observer; }

void dispatchDomEvent(Element* target, Event& event) {
    if (!target) return;
    if (event.isTrusted() && event.type() == "change") target->setUserTouched(true);
    const ElementHandle handle(target->document(), target);
    // Then SVG animations beginning or ending on it (begin="button.click").
    const auto tellAnimations = [&handle, &event] {
        if (Element* el = handle.get(); el && el->document()->svgAnimations())
            el->document()->svgAnimations()->noteEvent(el, event);
    };
    if (!event.isTrusted() || !g_observer.event) {
        dispatchAlongPath(target, event);
        tellAnimations();
        return;
    }
    const double begin = util::currentTimeMs();
    dispatchAlongPath(target, event);
    tellAnimations();
    g_observer.event(handle, event, begin, util::currentTimeMs());
}

void dispatchDomEventAtNode(Node* target, Event& event) {
    if (!target) return;
    if (target->nodeType() == NodeType::Element) {
        dispatchDomEvent(static_cast<Element*>(target), event);
        return;
    }
    dispatchAlongPath(target, event);
}

void dispatchDocumentEvent(Document* doc, Event& event) {
    if (!doc) return;
    if (Node* related = event.relatedNode()) event.setRelatedNode(retarget(related, nullptr));
    EventPath path;
    path.document = doc;
    path.window = doc->hasWindow() && event.type() != "load";
    event.setTargetToDocument(doc);
    {
        DispatchRecordScope recordScope({&event, &path});
        const auto live = [doc] { return Document::isLiveDocument(doc); };
        const auto atDocument = [&](bool capture) {
            if (event.propagationStopped() || !live()) return;
            event.setCurrentTargetToDocument(doc);
            event.setEventPhase(AT_TARGET);
            invokeListeners(doc->documentListeners(), event, capture, live);
        };
        const auto atWindow = [&](bool capture) {
            if (!path.window || event.propagationStopped() || !live()) return;
            event.setCurrentTargetToWindow();
            event.setEventPhase(capture ? CAPTURING_PHASE : BUBBLING_PHASE);
            invokeWindowListeners(doc, event, capture);
        };
        atWindow(true);
        atDocument(true);
        atDocument(false);
        if (event.bubbles()) atWindow(false);
    }
    endDispatch(event);
}

void dispatchScroll(Element* scroller, const char* type) {
    if (!scroller) return;
    Document* doc = scroller->document();
    const bool viewport = doc && doc->documentElement() == scroller;
    Event evt(type, /*bubbles=*/viewport, /*cancelable=*/false);
    evt.setIsTrusted(true);
    evt.setComposed(false);
    if (viewport) dispatchDocumentEvent(doc, evt);
    else dispatchDomEvent(scroller, evt);
}

void dispatchWindowEvent(Document* doc, Event& event) {
    if (!doc) return;
    if (Node* related = event.relatedNode()) event.setRelatedNode(retarget(related, nullptr));
    // An event dispatched AT the window: the window is its target and its
    // current target, and every listener runs at-target, the capture ones
    // first.
    EventPath path;
    path.window = true;
    event.setTargetToWindow();
    event.setCurrentTargetToWindow();
    event.setEventPhase(AT_TARGET);
    {
        DispatchRecordScope recordScope({&event, &path});
        for (const bool capture : {true, false}) {
            if (event.propagationStopped() || !Document::isLiveDocument(doc)) break;
            invokeWindowListeners(doc, event, capture);
        }
    }
    endDispatch(event);
}

std::vector<Node*> composedPath(const Event& event, Document*& reachesDocument, bool& reachesWindow) {
    reachesDocument = nullptr;
    reachesWindow = false;
    std::vector<Node*> out;
    const auto& records = dispatchRecords();
    for (auto it = records.rbegin(); it != records.rend(); ++it) {
        if (it->event != &event) continue;
        // Outward and inward from the current target, counting the closed trees
        // gone into: what is deeper than the least depth so far is hidden.
        const std::vector<EventPathEntry>& nodes = it->path->nodes;
        Node* current = event.currentTargetRoot();
        if (!current) current = event.currentTarget();
        if (!current) current = event.currentTargetNode();
        size_t at = nodes.size();   // the document's or the window's place
        for (size_t i = 0; current && i < nodes.size(); ++i)
            if (nodes[i].node.get() == current) at = i;
        int depth = 0, least = 0;
        for (size_t i = at; i-- > 0;) {
            if (nodes[i].closedRoot) ++depth;
            if (depth <= least)
                if (Node* n = nodes[i].node.get()) out.push_back(n);
            if (nodes[i].closedSlot) least = std::min(least, --depth);
        }
        std::reverse(out.begin(), out.end());
        depth = least = 0;
        if (at < nodes.size()) out.push_back(current);
        for (size_t i = at + 1; i < nodes.size(); ++i) {
            if (nodes[i].closedSlot) ++depth;
            if (depth <= least)
                if (Node* n = nodes[i].node.get()) out.push_back(n);
            if (nodes[i].closedRoot) least = std::min(least, --depth);
        }
        Document* doc = it->path->document;
        reachesDocument = doc && Document::isLiveDocument(doc) ? doc : nullptr;
        reachesWindow = it->path->window;
        break;
    }
    return out;
}

void advanceDocumentReadiness(Document* doc, const char* state) {
    if (!doc || doc->readyState() == state) return;
    doc->setReadyState(state);
    Event change("readystatechange", /*bubbles=*/false, /*cancelable=*/false);
    change.setIsTrusted(true);
    change.setComposed(false);
    dispatchDocumentEvent(doc, change);
}

void completeDocumentLoad(Document* doc, const std::function<void()>& loadFrames) {
    if (!doc || doc->readyState() == "complete") return;
    auto note = [doc](const char* milestone) {
        if (g_observer.loading) g_observer.loading(doc, milestone);
    };
    note("domInteractive");
    advanceDocumentReadiness(doc, "interactive");
    note("domContentLoadedEventStart");
    Event loaded("DOMContentLoaded", /*bubbles=*/true, /*cancelable=*/false);
    loaded.setIsTrusted(true);
    loaded.setComposed(false);
    dispatchDocumentEvent(doc, loaded);
    note("domContentLoadedEventEnd");
    if (loadFrames) loadFrames();
    note("domComplete");
    advanceDocumentReadiness(doc, "complete");
    // `load` is fired at the window only: no listener on the document or an
    // element hears it, as on the web.
    Event load("load", /*bubbles=*/false, /*cancelable=*/false);
    load.setIsTrusted(true);
    load.setComposed(false);
    note("loadEventStart");
    dispatchWindowEvent(doc, load);
    note("loadEventEnd");
}

} // namespace bro::dom
