#pragma once

// Custom elements (HTML 4.13): the registry of each window and the scoped ones
// script makes (host_custom_element_registry.cpp), and the reactions an
// element's class hears of itself by (host_custom_element_reactions.cpp).
// Which registry an element uses the tree keeps (dom/custom_registry.h).
//
// A reaction is not run where it arises. It joins its element's queue, and the
// element joins the queue of the DOM call under way, which runs them all when
// its own work is done: a connectedCallback sees the tree as appendChild left
// it. A call of several steps opens a CustomElementReactions; the
// onCustomElement* functions (host_globals_internal.h) open one of their own
// where there is none.

#include "bronze_host/host_globals_internal.h"
#include "bronze_host/host_runtime.h"
#include "dom/custom_registry.h"
#include "dom/node_handle.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace bro::dom {
class Document;
class Element;
class Node;
}  // namespace bro::dom

namespace bro::bronze_host {

enum class CustomCallback : uint8_t {
    Connected, Disconnected, Adopted, ConnectedMove, AttributeChanged,
    FormAssociated, FormReset, FormDisabled, FormStateRestore, Count
};
const char* customCallbackName(CustomCallback which);

struct CustomElementDef {
    std::string name;
    std::string localName;  // the name, or what `extends` says
    uint64_t compartment = 0;
    dom::RegistryId registry = dom::kWindowRegistry;  // the scoped one it is in, or this
    uint64_t window = 0;                              // and then of which compartment
    ev::Persistent ctor;
    ev::Persistent proto;
    ev::Persistent interfaceProto;  // of the native interface it has to extend
    bool plainInterface = true;     // which is HTMLElement
    // As the prototype had them when the class was defined; undefined for none.
    std::array<ev::Persistent, static_cast<size_t>(CustomCallback::Count)> callbacks;
    std::vector<std::string> observedAttributes;
    bool formAssociated = false;
    bool internalsDisabled = false;
    bool shadowDisabled = false;
    // The elements being upgraded, innermost last: each its wrapper until the
    // HTMLElement constructor has answered with it, undefined from then on.
    std::vector<ev::Persistent> constructing;

    bool customizedBuiltin() const { return localName != name; }
};
using CustomElementDefRef = std::shared_ptr<CustomElementDef>;

struct CustomReaction {
    enum class Kind : uint8_t { Upgrade, Call, FormState } kind = Kind::Call;
    CustomElementDefRef def;
    CustomCallback callback = CustomCallback::Connected;
    std::vector<ev::Persistent> args;
};

// What HostNodeState::custom holds for an element that is, or may become, a
// custom one.
struct CustomElementState {
    CustomElementDefRef def;  // set from the start of its upgrade
    bool upgraded = false;    // the constructor has run
    bool failed = false;      // it threw: the element is never tried again
    std::string is;           // createElement's { is }
    std::deque<CustomReaction> queue;
};

// The reactions of one DOM call. finish() runs them; what is left when a throw
// unwinds past it runs in a task.
class CustomElementReactions {
public:
    CustomElementReactions();
    ~CustomElementReactions();
    CustomElementReactions(const CustomElementReactions&) = delete;
    CustomElementReactions& operator=(const CustomElementReactions&) = delete;
    void finish();

private:
    friend void enqueueReacting(dom::Element* el);
    std::vector<ev::Persistent> elements_;  // their wrappers
    CustomElementReactions* outer_;
    bool open_ = true;
};

// A step that may be a whole DOM call or part of one: its reactions join the
// call under way, and are its own where there is none.
class JoinedCustomReactions {
public:
    JoinedCustomReactions();
    void finish() { if (own_) own_->finish(); }

private:
    std::optional<CustomElementReactions> own_;
};

// Whether any window has defined a custom element: what a caller asks before
// it works out anything on their account.
bool customElementsInUse();
// Runs what attribute writes of the engine's own (style, classList, dataset,
// a reflecting property) have queued. Cheap when nothing is.
void runCustomElementReactions();
// Queues a callback without arguments, and leaves running it to whoever runs
// the queue it joined.
void queueCustomElementCall(dom::Element* el, CustomCallback which);

// `el`, which has left its parent: onCustomElementDisconnected for one that
// was connected.
void onCustomElementRemoved(dom::Element* el, bool wasConnected);
// Around a call that puts other markup or text in `parent`: the elements that
// are its children no longer are told so, and the new ones upgraded. The
// <selectedcontent>s of the selects it changed follow too.
class CustomChildrenReplaced {
public:
    explicit CustomChildrenReplaced(dom::Node* parent);
    void finish();

private:
    JoinedCustomReactions reactions_;
    dom::Node* into_ = nullptr;
    std::vector<uint32_t> contentsBefore_;
    dom::Node* parent_ = nullptr;
    bool connected_ = false;
    std::vector<dom::ElementHandle> were_;
};
// `root` and all in it went from one document to another.
void onCustomElementAdopted(dom::Node* root, dom::Document* from, dom::Document* to);
// `root` is a fresh clone: its defined elements are upgraded, connected or not.
void onCustomElementCloned(dom::Node* root);
// dom::Element's attribute hook: `now` null for a removal.
void onCustomAttributeWritten(dom::Element* el, const std::string& qualifiedName, const std::string* old,
                              const std::string* now);

// The namespace the attribute writes within it are told with: what
// setAttributeNS was given. Without one it is the name's prefix's.
class CustomAttributeNamespace {
public:
    explicit CustomAttributeNamespace(const std::string& ns);
    ~CustomAttributeNamespace();
    CustomAttributeNamespace(const CustomAttributeNamespace&) = delete;
    CustomAttributeNamespace& operator=(const CustomAttributeNamespace&) = delete;

private:
    const std::string* outer_;
};

// createElement's part: the custom element `localName` (or `is`) names in
// `registry`, constructed now, or undefined when it names none. A constructor
// that fails is reported and answers an HTMLUnknownElement.
Value createCustomElement(dom::Document* doc, const std::string& localName, const std::string& is,
                          dom::RegistryId registry);

// The `customElementRegistry` of an options object, for something of `doc`:
// nothing when it is not there, and a throw for what is no registry and for
// another window's own.
std::optional<dom::RegistryId> customRegistryOption(Value options, const dom::Document* doc);
// The CustomElementRegistry object `id` is for something of `doc`, or null.
Value customRegistryValue(dom::RegistryId id, const dom::Document* doc);
// The `customElementRegistry` of an element.
Value elementRegistryValue(const dom::Element* el);
// The constructor body of the interfaces under HTMLElement, which only a
// customized built-in's `super()` may reach.
Value constructCustomizedBuiltin(Value newObject);
// Whether that is what `new` was asked for of an interface whose constructor
// is a factory too (Option, Audio, Image).
bool constructsCustomizedBuiltin(Value newObject);

// Between the two files.
CustomElementDefRef customDefinitionFor(dom::Element* el);
// Whether `def` is of the registry `el` uses now, or it uses none.
bool customDefinitionApplies(const CustomElementDef& def, const dom::Element* el);
// While `def`'s class is constructed for createElement or an upgrade: a class
// may be defined in several registries, and this says as which it is.
class ActiveCustomElement {
public:
    explicit ActiveCustomElement(const CustomElementDefRef& def);
    ~ActiveCustomElement();
    ActiveCustomElement(const ActiveCustomElement&) = delete;
    ActiveCustomElement& operator=(const ActiveCustomElement&) = delete;
};
CustomElementState&customStateFor(dom::Element* el);
CustomElementState* customStateIfAny(dom::Element* el);
void enqueueReacting(dom::Element* el);
void enqueueUpgrades(dom::Node* root);
void upgradeCustomElementNow(dom::Element* el, const CustomElementDefRef& def);
// Script is about to run inside a DOM call: its own calls have their own queues.
class CustomReactionBarrier {
public:
    CustomReactionBarrier();
    ~CustomReactionBarrier();
    CustomReactionBarrier(const CustomReactionBarrier&) = delete;
    CustomReactionBarrier& operator=(const CustomReactionBarrier&) = delete;

private:
    CustomElementReactions* outer_;
};

}  // namespace bro::bronze_host
