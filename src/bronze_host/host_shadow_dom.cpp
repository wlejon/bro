#include "bronze_host/host_shadow_dom.h"
#include "bronze_host/host_dom_lists.h"
#include "bronze_host/bronze_host.h"
#include "bronze_host/host_compartment.h"
#include "bronze_host/host_custom_elements.h"
#include "bronze_host/host_node.h"
#include "bronze_host/host_html_interfaces.h"
#include "bronze_host/host_builder.h"
#include "bronze_host/host_values.h"
#include "bronze_host/host_globals_internal.h"
#include "bronze_host/host_node_sweep.h"
#include "bronze_host/host_events.h"
#include "bronze_host/host_runtime.h"
#include "bronze_host/host_sanitizer.h"
#include "bronze_host/host_trusted_types.h"
#include "bronze_host/host_web_animations.h"
#include "dom/custom_registry.h"
#include "dom/declarative_shadow.h"
#include "dom/event.h"
#include "dom/node_handle.h"
#include "dom/serialize.h"
#include "dom/shadow_root.h"
#include "engine/engine.h"
#include "dom/element.h"
#include "dom/document.h"
#include "dom/text_node.h"

#include <memory>
#include <optional>
#include <span>
#include <string>
#include <unordered_set>
#include <vector>

namespace bro::bronze_host {

namespace {

HostClass g_shadowRootClass;

Value illegalConstructor(Value, std::span<const Value>) {
    return ev::throwTypeError("Illegal constructor");
}

// getHTML's { serializableShadowRoots, shadowRoots }.
dom::HtmlShadowOptions htmlShadowOptions(Value options) {
    dom::HtmlShadowOptions out;
    if (!ev::isObject(options)) return out;
    out.serializableShadowRoots = ev::toBool(ev::getProperty(options, "serializableShadowRoots"));
    ev::Persistent roots(ev::getProperty(options, "shadowRoots"));
    if (!ev::isObject(roots.get())) return out;
    const Value length = ev::getProperty(roots.get(), "length");
    if (!ev::isNumber(length)) return out;
    const uint32_t n = satCast<uint32_t>(ev::toDouble(length));
    for (uint32_t i = 0; i < n; ++i) {
        HostNodeState* st = hostNodeStateOfValue(ev::getElement(roots.get(), i));
        if (!st || !st->shadowRoot) break;
        out.shadowRoots.push_back(st->shadowRoot);
    }
    return out;
}

dom::Document* documentOfRoot(dom::ShadowRoot* root) {
    if (dom::Document* doc = root->document()) return doc;
    if (root->host() && root->host()->document()) return root->host()->document();
    return currentHostDocument();
}

// Whether the element's custom element class has turned shadow roots off
// (disabledFeatures).
bool shadowDisabledFor(dom::Element* el) {
    if (!customElementsInUse()) return false;
    const CustomElementDefRef def = customDefinitionFor(el);
    return def && def->shadowDisabled;
}

void decorateShadowRootProto(ObjectBuilder& b) {
    b.accessor("nodeType", [](Value, std::span<const Value>) -> Value {
        return ev::fromDouble(11);
    }, nullptr);

    // A ShadowRoot is a DocumentFragment, and every DocumentFragment reports
    // "#document-fragment" — that is what nodeName means for node type 11 and
    // what a serializer or a node-kind switch is written against.
    // "#shadow-root" is bro's own INTERNAL discriminator (dom::ShadowRoot::
    // nodeName, which the wrapper registry keys on) and was never a web-visible
    // name.
    b.accessor("nodeName", [](Value, std::span<const Value>) -> Value {
        return ev::fromUtf8("#document-fragment");
    }, nullptr);

    b.accessor("mode", [](Value self_, std::span<const Value>) -> Value {
        HostNodeState* st = hostNodeStateOfValue(self_);
        if (!st || !st->shadowRoot) return ev::undefined();
        return ev::fromUtf8(st->shadowRoot->modeString());
    }, nullptr);

    b.accessor("host", [](Value self_, std::span<const Value>) -> Value {
        HostNodeState* st = hostNodeStateOfValue(self_);
        if (!st || !st->shadowRoot) return ev::undefined();
        return hostElementValue(st->shadowRoot->host());
    }, nullptr);

    b.accessor("innerHTML",
        [](Value self_, std::span<const Value>) -> Value {
            HostNodeState* st = hostNodeStateOfValue(self_);
            if (!st || !st->shadowRoot) return ev::undefined();
            return ev::fromUtf8(dom::serializeHtmlWithShadow(st->shadowRoot, dom::HtmlShadowOptions{}));
        },
        [](Value self_, std::span<const Value> a) -> Value {
            HostNodeState* st = hostNodeStateOfValue(self_);
            if (!st || !st->shadowRoot) return ev::undefined();
            const ev::Persistent receiver(self_);
            const std::string html = trustedSinkTextOrEmpty(argAt(a, 0), TrustedKind::Html, "ShadowRoot innerHTML");
            if (!st->shadowRoot) return ev::undefined();
            CustomChildrenReplaced replaced(st->shadowRoot);
            st->shadowRoot->setInnerHTML(html, documentOfRoot(st->shadowRoot));
            replaced.finish();
            return ev::undefined();
        });

    const auto optionFlag = [&b](const char* name, bool dom::ShadowRoot::Options::* flag) {
        b.accessor(name, [flag](Value self_, std::span<const Value>) -> Value {
            HostNodeState* st = hostNodeStateOfValue(self_);
            if (!st || !st->shadowRoot) return ev::undefined();
            return ev::fromBool(st->shadowRoot->options().*flag);
        }, nullptr);
    };
    optionFlag("delegatesFocus", &dom::ShadowRoot::Options::delegatesFocus);
    optionFlag("clonable", &dom::ShadowRoot::Options::clonable);
    optionFlag("serializable", &dom::ShadowRoot::Options::serializable);

    b.def("setHTMLUnsafe", 1, [](Value self_, std::span<const Value> a) -> Value {
        HostNodeState* st = hostNodeStateOfValue(self_);
        if (!st || !st->shadowRoot) return ev::undefined();
        const ev::Persistent receiver(self_);
        const std::string html = trustedSinkText(argAt(a, 0), TrustedKind::Html, "ShadowRoot setHTMLUnsafe");
        if (!st->shadowRoot) return ev::undefined();
        if (hasSanitizerOption(argAt(a, 1))) {
            const ev::Persistent text(ev::fromUtf8(html));
            return setHtmlThroughSanitizer(receiver.get(), text.get(), argAt(a, 1));
        }
        CustomChildrenReplaced replaced(st->shadowRoot);
        dom::setHtmlUnsafe(st->shadowRoot, html, documentOfRoot(st->shadowRoot));
        replaced.finish();
        return ev::undefined();
    });

    b.def("getHTML", 0, [](Value self_, std::span<const Value> a) -> Value {
        HostNodeState* st = hostNodeStateOfValue(self_);
        if (!st || !st->shadowRoot) return ev::undefined();
        return ev::fromUtf8(dom::serializeHtmlWithShadow(st->shadowRoot, htmlShadowOptions(argAt(a, 0))));
    });

    b.def("querySelector", 1, [](Value self_, std::span<const Value> a) -> Value {
        HostNodeState* st = hostNodeStateOfValue(self_);
        if (!st || !st->shadowRoot) return ev::undefined();
        Value selV = argAt(a, 0);
        if (ev::isObject(selV) || ev::isUndefined(selV)) return ev::null();
        std::string sel = ev::toUtf8(selV);
        if (!dom::Element::isValidSelector(sel)) {
            return ev::throwValue(hostMakeDomError("SyntaxError", "'" + sel + "' is not a valid selector"));
        }
        return hostElementValue(st->shadowRoot->querySelector(sel));
    });

    b.def("querySelectorAll", 1, [](Value self_, std::span<const Value> a) -> Value {
        HostNodeState* st = hostNodeStateOfValue(self_);
        if (!st || !st->shadowRoot) return ev::undefined();
        Value selV = argAt(a, 0);
        if (ev::isObject(selV) || ev::isUndefined(selV)) return makeStaticNodeList({});
        std::string sel = ev::toUtf8(selV);
        if (!dom::Element::isValidSelector(sel)) {
            return ev::throwValue(hostMakeDomError("SyntaxError", "'" + sel + "' is not a valid selector"));
        }
        return makeStaticNodeList(st->shadowRoot->querySelectorAll(sel));
    });

    b.def("getElementById", 1, [](Value self_, std::span<const Value> a) -> Value {
        HostNodeState* st = hostNodeStateOfValue(self_);
        if (!st || !st->shadowRoot) return ev::undefined();
        Value idV = argAt(a, 0);
        if (ev::isObject(idV) || ev::isUndefined(idV)) return ev::null();
        return hostElementValue(st->shadowRoot->getElementById(ev::toUtf8(idV)));
    });

    b.accessor("children", [](Value self_, std::span<const Value>) -> Value {
        HostNodeState* st = hostNodeStateOfValue(self_);
        if (!st || !st->shadowRoot) return ev::undefined();
        return hostChildrenCollection(st);
    }, nullptr);

    b.accessor("firstElementChild", [](Value self_, std::span<const Value>) -> Value {
        HostNodeState* st = hostNodeStateOfValue(self_);
        if (!st || !st->shadowRoot) return ev::null();
        for (dom::Node* n : st->shadowRoot->childNodes()) {
            if (n->nodeType() == dom::NodeType::Element) {
                return hostElementValue(static_cast<dom::Element*>(n));
            }
        }
        return ev::null();
    }, nullptr);

    b.accessor("lastElementChild", [](Value self_, std::span<const Value>) -> Value {
        HostNodeState* st = hostNodeStateOfValue(self_);
        if (!st || !st->shadowRoot) return ev::null();
        const auto& kids = st->shadowRoot->childNodes();
        for (auto it = kids.rbegin(); it != kids.rend(); ++it) {
            if ((*it)->nodeType() == dom::NodeType::Element) {
                return hostElementValue(static_cast<dom::Element*>(*it));
            }
        }
        return ev::null();
    }, nullptr);

    b.accessor("childElementCount", [](Value self_, std::span<const Value>) -> Value {
        HostNodeState* st = hostNodeStateOfValue(self_);
        if (!st || !st->shadowRoot) return ev::fromDouble(0);
        size_t count = 0;
        for (dom::Node* n : st->shadowRoot->childNodes()) {
            if (n->nodeType() == dom::NodeType::Element) ++count;
        }
        return ev::fromDouble(count);
    }, nullptr);

    b.accessor("textContent",
        [](Value self_, std::span<const Value>) -> Value {
            HostNodeState* st = hostNodeStateOfValue(self_);
            if (!st || !st->shadowRoot) return ev::undefined();
            std::string text;
            for (dom::Node* n : st->shadowRoot->childNodes()) {
                if (n->nodeType() == dom::NodeType::Text) {
                    text += static_cast<dom::TextNode*>(n)->data();
                } else if (n->nodeType() == dom::NodeType::Element) {
                    text += static_cast<dom::Element*>(n)->textContent();
                }
            }
            return ev::fromUtf8(text);
        },
        [](Value self_, std::span<const Value> a) -> Value {
            HostNodeState* st = hostNodeStateOfValue(self_);
            if (!st || !st->shadowRoot) return ev::undefined();
            const ev::Persistent receiver(self_);
            const Value v = argAt(a, 0);
            const std::string text = ev::isUndefined(v) || ev::isNull(v) ? std::string() : hostDomString(v);
            dom::ShadowRoot* root = st->shadowRoot;
            if (!root) return ev::undefined();
            dom::Document* doc = documentOfRoot(root);
            hostReplaceChildren(root, text.empty() || !doc ? nullptr : doc->createTextNode(text));
            return ev::undefined();
        });

    b.accessor("slotAssignment", [](Value self_, std::span<const Value>) -> Value {
        HostNodeState* st = hostNodeStateOfValue(self_);
        if (!st || !st->shadowRoot) return ev::undefined();
        return ev::fromUtf8(st->shadowRoot->options().manualSlots ? "manual" : "named");
    }, nullptr);

    b.accessor("customElementRegistry", [](Value self_, std::span<const Value>) -> Value {
        HostNodeState* st = hostNodeStateOfValue(self_);
        if (!st || !st->shadowRoot) return ev::undefined();
        const dom::RegistryId id = dom::registryOf(st->shadowRoot);
        if (id == dom::kWindowRegistry && dom::inTemplateContent(st->shadowRoot)) return ev::null();
        return customRegistryValue(id, documentOfRoot(st->shadowRoot));
    }, nullptr);
    b.accessor("activeElement", [](Value self_, std::span<const Value>) -> Value {
        HostNodeState* st = hostNodeStateOfValue(self_);
        if (!st || !st->shadowRoot) return ev::null();
        return activeElementIn(documentOfRoot(st->shadowRoot), st->shadowRoot);
    }, nullptr);
    b.def("getAnimations", 0, [](Value self_, std::span<const Value>) -> Value {
        HostNodeState* st = hostNodeStateOfValue(self_);
        if (!st || !st->shadowRoot) return ev::throwTypeError("ShadowRoot.getAnimations: invalid receiver");
        return animationsIn(documentOfRoot(st->shadowRoot), st->shadowRoot);
    });
    b.def("elementFromPoint", 2, [](Value self_, std::span<const Value> a) -> Value {
        HostNodeState* st = hostNodeStateOfValue(self_);
        if (!st || !st->shadowRoot) return ev::null();
        return elementFromPointIn(documentOfRoot(st->shadowRoot), st->shadowRoot, a);
    });
    b.def("elementsFromPoint", 2, [](Value self_, std::span<const Value> a) -> Value {
        HostNodeState* st = hostNodeStateOfValue(self_);
        if (!st || !st->shadowRoot) return makeEmptyArray();
        return elementsFromPointIn(documentOfRoot(st->shadowRoot), st->shadowRoot, a);
    });

    b.accessor("onslotchange",
        [](Value self_, std::span<const Value>) -> Value {
            HostNodeState* st = hostNodeStateOfValue(self_);
            if (!st) return ev::null();
            const auto it = st->inlineFns.find("slotchange");
            return it == st->inlineFns.end() ? ev::null() : it->second->fn.get();
        },
        [](Value self_, std::span<const Value> a) -> Value {
            HostNodeState* st = hostNodeStateOfValue(self_);
            if (!st || !st->shadowRoot) return ev::undefined();
            const Value fn = argAt(a, 0);
            const bool holds = ev::isObject(fn) || ev::isFunction(fn);
            const auto had = st->inlineFns.find("slotchange");
            if (had != st->inlineFns.end()) {
                // One set over another takes its place among the listeners.
                if (holds) {
                    had->second->fn.set(fn);
                    had->second->realm = currentHostDocument();
                    return ev::undefined();
                }
                st->shadowRoot->removeEventListener(dom::ListenerHandle{st->inlineHandles["slotchange"]});
                st->inlineHandles.erase("slotchange");
                st->inlineFns.erase(had);
                return ev::undefined();
            }
            if (!holds) return ev::undefined();
            auto ref = std::make_shared<ListenerRef>();
            ref->fn.set(fn);
            ref->self.set(self_);
            ref->realm = currentHostDocument();
            const dom::ListenerHandle handle =
                st->shadowRoot->addEventListener("slotchange", [ref](dom::Event& evt) {
                    callBronzeListener(ref->fn, ref->self, evt, "ShadowRoot onslotchange listener",
                                       listenerRealm(*ref), ListenerCall::Handler);
                });
            if (handle) {
                st->inlineHandles["slotchange"] = handle.id;
                st->inlineFns.insert_or_assign("slotchange", ref);
            }
            return ev::undefined();
        });
}

// ---- slotchange --------------------------------------------------------
// DOM "signal a slot change": a slot whose assigned nodes changed gets a
// `slotchange` (bubbling, not composed) at the next microtask checkpoint.
// The tree names the slots (ShadowRoot::setSlotSignalHook), once each here
// until then.
struct PendingSlotChanges {
    std::vector<dom::ElementHandle> slots;
    std::unordered_set<uint32_t> ids;
    bool scheduled = false;
};

PendingSlotChanges& pendingSlotChanges() {
    static auto* p = new PendingSlotChanges();
    return *p;
}

void flushSlotChanges() {
    PendingSlotChanges& p = pendingSlotChanges();
    p.scheduled = false;
    std::vector<dom::ElementHandle> slots;
    slots.swap(p.slots);
    p.ids.clear();
    engine::Engine* engine = hostEngine();
    for (const dom::ElementHandle& handle : slots) {
        dom::Element* slot = handle.get();
        if (!slot || !engine) continue;
        // Worked out now: what the next change is compared with.
        if (dom::ShadowRoot* root = slot->containingShadowRoot()) root->distributeSlots();
        dom::Event evt("slotchange", /*bubbles=*/true, /*cancelable=*/false);
        evt.setIsTrusted(true);
        evt.setComposed(false);
        engine->dispatchElementEvent(slot, evt);
    }
}

void onSlotSignalled(dom::Element* slot) {
    if (!slot->document()) return;
    PendingSlotChanges& p = pendingSlotChanges();
    if (!p.ids.insert(slot->nodeId()).second) return;
    p.slots.emplace_back(slot->document(), slot);
    if (p.scheduled) return;
    p.scheduled = true;
    // A microtask (a resolved promise's reaction) where script can run; a
    // task where none is current (a document built by the engine itself).
    if (!ev::currentRealm()) {
        postHostTask(flushSlotChanges);
        return;
    }
    ev::Persistent promise(ev::createPromise());
    ev::resolvePromise(promise.get(), ev::undefined());
    ev::Persistent then(ev::getProperty(promise.get(), "then"));
    ev::Persistent reaction(ev::makeFunction(
        [](Value, std::span<const Value>) -> Value {
            flushSlotChanges();
            return ev::undefined();
        },
        1));
    if (!ev::isFunction(then.get())) {
        postHostTask(flushSlotChanges);
        return;
    }
    Value arg = reaction.get();
    ev::CallResult r = ev::call(then.get(), promise.get(), std::span<const Value>(&arg, 1));
    if (r.thrown) postHostTask(flushSlotChanges);
}

}  // namespace

const HostClass& shadowRootHostClass() {
    return g_shadowRootClass;
}

void installShadowRootClass() {
    if (!firstInRealm(&g_shadowRootClass)) return;

    dom::ShadowRoot::setSlotSignalHook(&onSlotSignalled);
    dom::setShadowHostQuery([](dom::Element* el) { return !shadowDisabledFor(el); });
    g_shadowRootClass.install("ShadowRoot", 0, illegalConstructor, decorateShadowRootProto);
    g_shadowRootClass.inherit(documentFragmentHostClass());

    ev::registerGlobal("ShadowRoot", g_shadowRootClass.constructor());
}

Value hostShadowRootValue(dom::ShadowRoot* sr) {
    if (!sr) return ev::null();
    HostNodeState* st = hostNodeStateFor(sr);
    if (!st->shadowRoot) st->shadowRoot = sr;
    Value existing = st->jsObj.get();
    if (!ev::isUndefined(existing)) return existing;

    Value v = shadowRootHostClass().make(st, stateHandleDtor(st));
    st->jsObj.set(v);
    return v;
}

void decorateElementShadow(ObjectBuilder& b) {
    b.def("attachShadow", 1, [](Value self_, std::span<const Value> a) -> Value {
        dom::Element* el = hostElementOf(self_);
        if (!el) {
            return ev::throwTypeError("attachShadow: receiver is not an Element");
        }
        const ev::Persistent receiver(self_);
        const ev::Persistent init(argAt(a, 0));
        if (!ev::isObject(init.get())) {
            return ev::throwTypeError("attachShadow: options must be an object");
        }
        const auto option = [&init](const char* name) { return ev::getProperty(init.get(), name); };
        const std::string mode = hostDomString(option("mode"));
        if (mode != "open" && mode != "closed") {
            return ev::throwTypeError("attachShadow: mode must be 'open' or 'closed'");
        }
        dom::ShadowRoot::Mode srMode = (mode == "closed")
            ? dom::ShadowRoot::Mode::Closed
            : dom::ShadowRoot::Mode::Open;
        dom::ShadowRoot::Options wanted;
        wanted.delegatesFocus = ev::toBool(option("delegatesFocus"));
        wanted.clonable = ev::toBool(option("clonable"));
        wanted.serializable = ev::toBool(option("serializable"));
        if (const ev::Persistent slots(option("slotAssignment")); !ev::isUndefined(slots.get())) {
            const std::string how = hostDomString(slots.get());
            if (how != "named" && how != "manual") {
                return ev::throwTypeError("attachShadow: slotAssignment must be 'named' or 'manual'");
            }
            wanted.manualSlots = how == "manual";
        }
        el = hostElementOf(receiver.get());
        if (!el) return ev::undefined();
        const std::optional<dom::RegistryId> given = customRegistryOption(init.get(), el->document());
        el = hostElementOf(receiver.get());
        if (!el) return ev::undefined();
        wanted.registry = given ? *given : dom::documentRegistry(el->document());
        if (!dom::isValidShadowHost(el) || shadowDisabledFor(el)) {
            return ev::throwValue(hostMakeDomError("NotSupportedError", "attachShadow: this element may not have a shadow root"));
        }
        if (dom::ShadowRoot* had = el->shadowRoot()) {
            // A root its markup declared is handed over once, emptied.
            if (!had->options().declarative || had->mode() != srMode) {
                return ev::throwValue(hostMakeDomError("NotSupportedError", "attachShadow: the element has a shadow root already"));
            }
            had->options().declarative = false;
            CustomChildrenReplaced replaced(had);
            had->setInnerHTML("", documentOfRoot(had));
            replaced.finish();
            el = hostElementOf(receiver.get());
            had = el ? el->shadowRoot() : nullptr;
            return hostShadowRootValue(had);
        }
        dom::ShadowRoot* sr = el->attachShadow(srMode);
        if (!sr) {
            return ev::throwValue(hostMakeDomError("NotSupportedError", "attachShadow: this element may not have a shadow root"));
        }
        sr->options() = wanted;
        if (wanted.registry != dom::kWindowRegistry) dom::setRegistry(sr, wanted.registry);
        return hostShadowRootValue(sr);
    });

    b.def("setHTMLUnsafe", 1, [](Value self_, std::span<const Value> a) -> Value {
        const ev::Persistent receiver(self_);
        if (!hostElementOf(self_)) return ev::throwTypeError("setHTMLUnsafe: receiver is not an Element");
        const std::string html = trustedSinkText(argAt(a, 0), TrustedKind::Html, "Element setHTMLUnsafe");
        dom::Element* el = hostElementOf(receiver.get());
        if (!el) return ev::undefined();
        if (hasSanitizerOption(argAt(a, 1))) {
            const ev::Persistent text(ev::fromUtf8(html));
            return setHtmlThroughSanitizer(receiver.get(), text.get(), argAt(a, 1));
        }
        CustomChildrenReplaced replaced(el);
        dom::setHtmlUnsafe(el, html);
        replaced.finish();
        return ev::undefined();
    });

    b.def("getHTML", 0, [](Value self_, std::span<const Value> a) -> Value {
        dom::Element* el = hostElementOf(self_);
        if (!el) return ev::throwTypeError("getHTML: receiver is not an Element");
        return ev::fromUtf8(dom::serializeHtmlWithShadow(el, htmlShadowOptions(argAt(a, 0))));
    });

    b.accessor("shadowRoot",
               [](Value self_, std::span<const Value>) -> Value {
                   dom::Element* el = hostElementOf(self_);
                   if (!el) return ev::undefined();
                   dom::ShadowRoot* sr = el->shadowRoot();
                   if (sr && sr->mode() == dom::ShadowRoot::Mode::Open) {
                       return hostShadowRootValue(sr);
                   }
                   return ev::null();
               },
               nullptr);

    b.accessor("customElementRegistry",
               [](Value self_, std::span<const Value>) -> Value {
                   const dom::Element* el = hostElementOf(self_);
                   return el ? elementRegistryValue(el) : ev::undefined();
               },
               nullptr);

    // (`slot` is a reflected attribute: host_reflect.cpp.)
    b.accessor("assignedSlot", assignedSlotOf, nullptr);
}

// The <slot> a child of a shadow host was assigned to; null where the shadow
// tree is closed.
Value assignedSlotOf(Value self, std::span<const Value>) {
    dom::Node* n = hostNodeOf(self);
    if (!n) return ev::throwTypeError("Illegal invocation");
    const dom::Element* parent = n->parentElement();
    const dom::ShadowRoot* root = parent ? parent->shadowRoot() : nullptr;
    if (!root || root->mode() == dom::ShadowRoot::Mode::Closed) return ev::null();
    return hostElementValue(root->assignedSlot(n));
}

void decorateSlotProto(ObjectBuilder& b) {
    b.def("assign", 0, [](Value self, std::span<const Value> a) -> Value {
        dom::Element* slot = hostElementOf(self);
        if (!slot) return ev::throwTypeError("Illegal invocation");
        std::vector<dom::Node*> nodes;
        for (const Value& v : a) {
            dom::Node* n = hostNodeOf(v);
            const bool element = n && n->nodeType() == dom::NodeType::Element &&
                                 !static_cast<dom::Element*>(n)->isTemplateContent();
            if (!element && !(n && n->nodeType() == dom::NodeType::Text)) {
                return ev::throwTypeError("Failed to execute 'assign' on 'HTMLSlotElement': the value is neither "
                                          "an Element nor a Text.");
            }
            nodes.push_back(n);
        }
        dom::ShadowRoot::assignManually(slot, nodes);
        return ev::undefined();
    });
    // What it was assigned, or with { flatten } what it shows.
    const auto defAssigned = [&b](const char* name, bool elementsOnly) {
        b.def(name, 0, [elementsOnly](Value self, std::span<const Value> a) -> Value {
            dom::Element* slot = hostElementOf(self);
            if (!slot) return ev::throwTypeError("Illegal invocation");
            const Value options = argAt(a, 0);
            const bool flatten = ev::isObject(options) && ev::toBool(ev::getProperty(options, "flatten"));
            const dom::ShadowRoot* root = slot->containingShadowRoot();
            std::vector<dom::Node*> nodes;
            if (flatten) nodes = dom::ShadowRoot::flattenedNodes(slot);
            else if (root) nodes = root->assignedNodes(slot);
            if (elementsOnly)
                std::erase_if(nodes, [](const dom::Node* n) { return n->nodeType() != dom::NodeType::Element; });
            return hostArrayOf(nodes.size(), [&nodes](size_t i) { return hostNodeValue(nodes[i]); });
        });
    };
    defAssigned("assignedNodes", false);
    defAssigned("assignedElements", true);
}

}  // namespace bro::bronze_host
