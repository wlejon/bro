// Custom element reactions (host_custom_elements.h): what the DOM calls tell
// of, queued per element and run when the call is done; and the upgrade, which
// is a reaction itself.

#include "bronze_host/host_custom_elements.h"

#include "bronze_host/host_compartment.h"
#include "bronze_host/host_document.h"
#include "bronze_host/host_element.h"
#include "bronze_host/host_element_internals.h"
#include "bronze_host/host_node.h"
#include "bronze_host/host_selected_content.h"
#include "bronze_host/host_values.h"

#include "dom/control_state.h"
#include "dom/document.h"
#include "dom/element.h"
#include "dom/element_internals.h"
#include "dom/shadow_root.h"

#include <algorithm>
#include <iterator>
#include <string_view>
#include <utility>

namespace bro::bronze_host {

namespace {

thread_local CustomElementReactions* t_current = nullptr;
thread_local const std::string* t_attributeNs = nullptr;

// What reacted with no DOM call to run it: runCustomElementReactions(), or the
// task posted with the first.
struct Loose {
    std::vector<ev::Persistent> elements;
    bool posted = false;
};
Loose& loose() {
    static thread_local auto* l = new Loose();  // outlives the runtime's own teardown
    return *l;
}

void callCallback(dom::Element* el, const CustomReaction& r) {
    const ev::Persistent& fn = r.def->callbacks[static_cast<size_t>(r.callback)];
    if (ev::isUndefined(fn.get())) return;
    const CompartmentScope scope(compartmentById(r.def->compartment));
    if (!scope.entered()) return;
    const CustomReactionBarrier barrier;
    const ev::Persistent self(hostElementValue(el));
    std::vector<Value> args;
    for (const ev::Persistent& a : r.args) args.push_back(a.get());
    const ev::CallResult result = ev::call(fn.get(), self.get(), args);
    if (result.thrown) reportBronzeError(customCallbackName(r.callback), result.value);
}

void runQueueOf(const ev::Persistent& wrapper) {
    while (dom::Element* el = hostElementOf(wrapper.get())) {
        CustomElementState* st = customStateIfAny(el);
        if (!st || st->queue.empty()) return;
        const CustomReaction r = std::move(st->queue.front());
        st->queue.pop_front();
        switch (r.kind) {
            case CustomReaction::Kind::Upgrade: upgradeCustomElementNow(el, r.def); break;
            case CustomReaction::Kind::Call: callCallback(el, r); break;
            case CustomReaction::Kind::FormState: tellFormState(el); break;
        }
    }
}

void runAll(std::vector<ev::Persistent> elements) {
    for (const ev::Persistent& e : elements) runQueueOf(e);
}

void leaveForTask(std::vector<ev::Persistent>& elements) {
    Loose& l = loose();
    for (ev::Persistent& e : elements) l.elements.push_back(std::move(e));
    elements.clear();
    if (l.posted) return;
    l.posted = true;
    postHostTask([] {
        loose().posted = false;
        runCustomElementReactions();
    });
}

bool observes(const CustomElementDef& def, const std::string& name) {
    return std::find(def.observedAttributes.begin(), def.observedAttributes.end(), name) !=
           def.observedAttributes.end();
}

CustomReaction attributeReaction(const CustomElementDefRef& def, const std::string& local, const std::string* old,
                                 const std::string* now, const std::string& ns) {
    CustomReaction r;
    r.def = def;
    r.callback = CustomCallback::AttributeChanged;
    r.args.emplace_back(ev::fromUtf8(local));
    r.args.emplace_back(old ? ev::fromUtf8(*old) : ev::null());
    r.args.emplace_back(now ? ev::fromUtf8(*now) : ev::null());
    r.args.emplace_back(ns.empty() ? ev::null() : ev::fromUtf8(ns));
    return r;
}

std::string localPart(const std::string& qualified) {
    const size_t colon = qualified.find(':');
    return colon == std::string::npos ? qualified : qualified.substr(colon + 1);
}

std::string namespaceOf(const std::string& qualified) {
    if (t_attributeNs) return *t_attributeNs;
    if (qualified == "xmlns" || qualified.starts_with("xmlns:")) return "http://www.w3.org/2000/xmlns/";
    if (qualified.starts_with("xlink:")) return "http://www.w3.org/1999/xlink";
    if (qualified.starts_with("xml:")) return "http://www.w3.org/XML/1998/namespace";
    return {};
}

bool hasCallback(const CustomElementDef& def, CustomCallback which) {
    return !ev::isUndefined(def.callbacks[static_cast<size_t>(which)].get());
}

void enqueueCall(dom::Element* el, CustomElementState& st, CustomCallback which, std::vector<ev::Persistent> args = {}) {
    if (!hasCallback(*st.def, which)) return;
    CustomReaction r;
    r.def = st.def;
    r.callback = which;
    r.args = std::move(args);
    st.queue.push_back(std::move(r));
    enqueueReacting(el);
}

void enqueueFormState(dom::Element* el, CustomElementState& st) {
    if (!st.def->formAssociated) return;
    CustomReaction r;
    r.kind = CustomReaction::Kind::FormState;
    r.def = st.def;
    st.queue.push_back(std::move(r));
    enqueueReacting(el);
}

CustomElementState* upgradedState(dom::Element* el) {
    if (!el->customDefined()) return nullptr;
    CustomElementState* st = customStateIfAny(el);
    return st && st->upgraded ? st : nullptr;
}

// Shadow-including tree order: an element, its shadow tree, its children.
// `fn` runs no script, so the tree holds still.
template <typename Fn>
void eachElement(dom::Node* node, const Fn& fn) {
    if (!node) return;
    if (node->nodeType() == dom::NodeType::Element) {
        auto* el = static_cast<dom::Element*>(node);
        fn(el);
        if (dom::ShadowRoot* sr = el->shadowRoot())
            for (dom::Node* kid : sr->childNodes()) eachElement(kid, fn);
    }
    for (dom::Node* kid : node->childNodes()) eachElement(kid, fn);
}

void enqueueUpgrade(dom::Element* el) {
    const CustomElementDefRef def = customDefinitionFor(el);
    if (!def) return;
    CustomElementState& st = customStateFor(el);
    if (st.def || st.failed) return;
    CustomReaction r;
    r.kind = CustomReaction::Kind::Upgrade;
    r.def = def;
    st.queue.push_back(std::move(r));
    enqueueReacting(el);
}

}  // namespace

const char* customCallbackName(CustomCallback which) {
    static constexpr const char* kNames[] = {
        "connectedCallback", "disconnectedCallback", "adoptedCallback", "connectedMoveCallback",
        "attributeChangedCallback", "formAssociatedCallback", "formResetCallback", "formDisabledCallback",
        "formStateRestoreCallback"};
    static_assert(std::size(kNames) == static_cast<size_t>(CustomCallback::Count));
    return kNames[static_cast<size_t>(which)];
}

// ---------------------------------------------------------------------------
// The queues
// ---------------------------------------------------------------------------

CustomElementReactions::CustomElementReactions() : outer_(t_current) { t_current = this; }

CustomElementReactions::~CustomElementReactions() {
    if (!open_) return;
    t_current = outer_;
    if (!elements_.empty()) leaveForTask(elements_);
}

void CustomElementReactions::finish() {
    if (!open_) return;
    open_ = false;
    t_current = outer_;
    if (!elements_.empty()) runAll(std::move(elements_));
}

JoinedCustomReactions::JoinedCustomReactions() {
    if (!t_current && customElementsInUse()) own_.emplace();
}

CustomReactionBarrier::CustomReactionBarrier() : outer_(t_current) { t_current = nullptr; }
CustomReactionBarrier::~CustomReactionBarrier() { t_current = outer_; }

CustomAttributeNamespace::CustomAttributeNamespace(const std::string& ns) : outer_(t_attributeNs) { t_attributeNs = &ns; }
CustomAttributeNamespace::~CustomAttributeNamespace() { t_attributeNs = outer_; }

void enqueueReacting(dom::Element* el) {
    std::vector<ev::Persistent> one;
    one.emplace_back(hostElementValue(el));
    if (t_current) t_current->elements_.push_back(std::move(one[0]));
    else leaveForTask(one);
}

void runCustomElementReactions() {
    Loose& l = loose();
    if (l.elements.empty()) return;
    runAll(std::exchange(l.elements, {}));
}

// ---------------------------------------------------------------------------
// The upgrade
// ---------------------------------------------------------------------------

void enqueueUpgrades(dom::Node* root) {
    eachElement(root, [](dom::Element* el) { enqueueUpgrade(el); });
}

void upgradeCustomElementNow(dom::Element* el, const CustomElementDefRef& def) {
    CustomElementState& st = customStateFor(el);
    if (st.def || st.failed) return;
    const CompartmentScope scope(compartmentById(def->compartment));
    if (!scope.entered()) return;
    st.def = def;
    // Everything about it that its class would have heard, had it been there.
    if (hasCallback(*def, CustomCallback::AttributeChanged)) {
        const auto tell = [&](const std::string& name, const std::string& value) {
            const std::string local = localPart(name);
            if (observes(*def, local))
                st.queue.push_back(attributeReaction(def, local, nullptr, &value, namespaceOf(name)));
        };
        for (const auto& [name, value] : el->attributes()) tell(name, value);
        if (el->hasAttribute("style")) tell("style", el->getAttribute("style"));
    }
    if (dom::isConnected(el)) {
        CustomReaction r;
        r.def = def;
        r.callback = CustomCallback::Connected;
        st.queue.push_back(std::move(r));
    }

    const ev::Persistent wrapper(hostElementValue(el));
    if (def->formAssociated) el->ensureInternals().formAssociated = true;
    def->constructing.emplace_back(wrapper.get());
    const ev::CallResult made = ev::catchThrow([&]() -> Value {
        if (def->shadowDisabled && el->shadowRoot()) {
            return ev::throwValue(hostMakeDomError(
                "NotSupportedError", "<" + def->name + "> has a shadow root, which its class disables"));
        }
        // It may have been adopted, into another window's registry, since the
        // upgrade was queued.
        if (!customDefinitionApplies(*def, el))
            return ev::throwTypeError("<" + def->name + "> is not defined in the registry the element has now");
        const CustomReactionBarrier barrier;
        const ActiveCustomElement active(def);
        const ev::CallResult r = ev::construct(def->ctor.get(), {});
        if (r.thrown) return ev::throwValue(r.value);
        if (r.value != wrapper.get())
            return ev::throwTypeError("the constructor of <" + def->name + "> answered another object");
        return r.value;
    });
    def->constructing.pop_back();

    // (The constructor may have done anything, the element's end included.)
    el = hostElementOf(wrapper.get());
    CustomElementState* now = el ? customStateIfAny(el) : nullptr;
    if (made.thrown) {
        const ev::Persistent error(made.value);
        if (now) {
            now->def = nullptr;
            now->failed = true;
            now->queue.clear();
            if (def->formAssociated) el->ensureInternals().formAssociated = false;
        }
        reportBronzeError("customElements", error.get());
        return;
    }
    if (!now) return;
    now->upgraded = true;
    el->setCustomDefined();
    dom::noteControlChange(el);
    if (def->formAssociated) {
        CustomReaction r;
        r.kind = CustomReaction::Kind::FormState;
        r.def = def;
        now->queue.push_back(std::move(r));
    }
    // createElement upgrades outside any queue.
    runQueueOf(wrapper);
}

// ---------------------------------------------------------------------------
// What the DOM calls tell
// ---------------------------------------------------------------------------

void onCustomElementConnected(dom::Element* el) {
    if (!el || !customElementsInUse()) return;
    JoinedCustomReactions reactions;
    const bool connected = dom::isConnected(el);
    bool distant = dom::isHtmlTag(el, "LEGEND");
    eachElement(el, [&](dom::Element* e) {
        distant = distant || e->hasAttribute("id");
        if (CustomElementState* st = upgradedState(e)) {
            if (connected) enqueueCall(e, *st, CustomCallback::Connected);
            enqueueFormState(e, *st);
        } else if (connected) {
            enqueueUpgrade(e);
        }
    });
    if (distant) noteDistantFormChange();
    reactions.finish();
}

void onCustomElementRemoved(dom::Element* el, bool wasConnected) {
    if (!el || !customElementsInUse()) return;
    JoinedCustomReactions reactions;
    bool distant = dom::isHtmlTag(el, "LEGEND");
    eachElement(el, [&](dom::Element* e) {
        distant = distant || e->hasAttribute("id");
        CustomElementState* st = upgradedState(e);
        if (!st) return;
        if (wasConnected) enqueueCall(e, *st, CustomCallback::Disconnected);
        enqueueFormState(e, *st);
    });
    if (distant) noteDistantFormChange();
    reactions.finish();
}

void onCustomElementDisconnected(dom::Element* el) { onCustomElementRemoved(el, true); }

CustomChildrenReplaced::CustomChildrenReplaced(dom::Node* parent) : into_(parent), contentsBefore_(selectedContentIds(parent)) {
    if (!parent || !customElementsInUse()) return;
    parent_ = parent;
    connected_ = dom::isConnected(parent);
    for (dom::Node* kid : parent->childNodes())
        if (kid->nodeType() == dom::NodeType::Element) were_.emplace_back(kid->document(), static_cast<dom::Element*>(kid));
}

void CustomChildrenReplaced::finish() {
    if (parent_) {
        for (const dom::ElementHandle& h : were_)
            if (dom::Element* el = h.get(); el && el->parentNode() != parent_) onCustomElementRemoved(el, connected_);
        upgradeCustomElementsInSubtree(parent_);
        parent_ = nullptr;
    }
    selectedContentParsed(std::exchange(into_, nullptr), contentsBefore_);
    reactions_.finish();
}

void onCustomElementAdopted(dom::Node* root, dom::Document* from, dom::Document* to) {
    if (!root || from == to || !customElementsInUse()) return;
    JoinedCustomReactions reactions;
    eachElement(root, [&](dom::Element* e) {
        CustomElementState* st = upgradedState(e);
        if (!st || !hasCallback(*st->def, CustomCallback::Adopted)) return;
        std::vector<ev::Persistent> args;
        args.emplace_back(from ? hostDocumentObject(from) : ev::null());
        args.emplace_back(hostDocumentObject(to));
        enqueueCall(e, *st, CustomCallback::Adopted, std::move(args));
    });
    reactions.finish();
}

void onCustomElementMoved(dom::Element* el) {
    if (!el || !customElementsInUse() || !dom::isConnected(el)) return;
    JoinedCustomReactions reactions;
    eachElement(el, [](dom::Element* e) {
        CustomElementState* st = upgradedState(e);
        if (!st) return;
        if (hasCallback(*st->def, CustomCallback::ConnectedMove)) {
            enqueueCall(e, *st, CustomCallback::ConnectedMove);
        } else {
            enqueueCall(e, *st, CustomCallback::Disconnected);
            enqueueCall(e, *st, CustomCallback::Connected);
        }
        enqueueFormState(e, *st);
    });
    reactions.finish();
}

void onCustomElementCloned(dom::Node* root) {
    if (!root || !customElementsInUse()) return;
    JoinedCustomReactions reactions;
    enqueueUpgrades(root);
    reactions.finish();
}

// Markup put under `root`: parsed elsewhere, so nothing in it is constructed
// yet, and only what is in the document, or has a scoped registry, is now.
void upgradeCustomElementsInSubtree(dom::Node* root) {
    if (!root || !customElementsInUse()) return;
    if (!dom::isConnected(root)) {
        const auto* shadow = dynamic_cast<const dom::ShadowRoot*>(root);
        const auto* el = shadow ? nullptr : dynamic_cast<const dom::Element*>(root);
        if (!dom::isScopedRegistry(shadow ? dom::registryOf(shadow) : el ? dom::registryOf(el) : dom::kNullRegistry)) return;
    }
    JoinedCustomReactions reactions;
    const auto tell = [](dom::Node* kid) { eachElement(kid, [](dom::Element* el) { enqueueUpgrade(el); }); };
    for (dom::Node* kid : root->childNodes()) tell(kid);
    noteDistantFormChange();
    reactions.finish();
}

void onCustomAttributeWritten(dom::Element* el, const std::string& qualifiedName, const std::string* old,
                              const std::string* now) {
    CustomElementState* st = upgradedState(el);
    if (!st || !hasCallback(*st->def, CustomCallback::AttributeChanged)) return;
    const std::string local = localPart(qualifiedName);
    if (!observes(*st->def, local)) return;
    st->queue.push_back(attributeReaction(st->def, local, old, now, namespaceOf(qualifiedName)));
    enqueueReacting(el);
}

// The write itself told onCustomAttributeWritten; what is left is the form
// control's part, and running what was queued.
void onCustomElementAttributeChanged(dom::Element* el, const std::string& name, const char*, const char*) {
    if (el) noteFormAttribute(el, name);
    runCustomElementReactions();
}

void queueCustomElementCall(dom::Element* el, CustomCallback which) {
    if (CustomElementState* st = el ? upgradedState(el) : nullptr) enqueueCall(el, *st, which);
}

void callCustomElement(dom::Element* el, const char* name, std::span<const Value> args) {
    CustomElementState* st = el ? upgradedState(el) : nullptr;
    if (!st) return;
    std::vector<ev::Persistent> kept;
    for (const Value& a : args) kept.emplace_back(a);
    for (size_t i = 0; i < static_cast<size_t>(CustomCallback::Count); ++i) {
        if (std::string_view(customCallbackName(static_cast<CustomCallback>(i))) != name) continue;
        JoinedCustomReactions reactions;
        enqueueCall(el, *st, static_cast<CustomCallback>(i), std::move(kept));
        reactions.finish();
        return;
    }
}

}  // namespace bro::bronze_host
