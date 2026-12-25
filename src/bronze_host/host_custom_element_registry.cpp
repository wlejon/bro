// window.customElements, and the constructors an element class's super() ends
// in (host_custom_elements.h).
//
// Each compartment (host_compartment.h) has one of its own: a window's
// CustomElementRegistry is its own, so a frame defining <x-row> neither
// defines it for its parent nor collides with the parent's <x-row>, and a
// constructor one frame registered is never run against another's elements.
// `new CustomElementRegistry()` makes a scoped one, for the documents, shadow
// roots and elements that are given it.

#include "bronze_host/host_custom_elements.h"

#include "bronze_host/host_builder.h"
#include "bronze_host/host_class.h"
#include "bronze_host/host_compartment.h"
#include "bronze_host/host_context.h"
#include "bronze_host/host_element.h"
#include "bronze_host/host_global_kinds.h"
#include "bronze_host/host_html_interfaces.h"
#include "bronze_host/host_node.h"
#include "bronze_host/host_values.h"

#include "dom/custom_registry.h"
#include "dom/document.h"
#include "dom/element.h"
#include "dom/element_internals.h"
#include "dom/shadow_root.h"

#include <algorithm>
#include <cctype>
#include <iterator>
#include <string_view>
#include <unordered_map>
#include <utility>

namespace bro::bronze_host {

namespace {

struct Registry {
    std::unordered_map<std::string, CustomElementDefRef> byName;
    std::unordered_map<std::string, ev::Persistent> awaited;  // whenDefined's promises
    ev::Persistent object;      // its CustomElementRegistry
    uint64_t compartment = 0;   // that it was made in
    bool extends = false;       // a customized built-in is among them
    bool defining = false;      // define() is reading a class
};

// Which registry: a compartment's own by its id, a scoped one by the tree's.
constexpr uint64_t kScopedBit = 1ull << 63;
constexpr uint64_t scopedKey(dom::RegistryId id) { return id | kScopedBit; }
constexpr bool isScopedKey(uint64_t key) { return (key & kScopedBit) != 0; }
constexpr dom::RegistryId registryIdOf(uint64_t key) {
    return isScopedKey(key) ? key & ~kScopedBit : dom::kWindowRegistry;
}

struct CustomElementsHost {
    std::unordered_map<uint64_t, Registry> registries;
    size_t defined = 0;
};

HostClass g_registryClass;

CustomElementsHost& host() { return hostContext().slot<CustomElementsHost>(HostSlot::CustomElements); }
CustomElementsHost* hostIfPresent() { return hostContext().slotIfPresent<CustomElementsHost>(HostSlot::CustomElements); }

Registry& registryAt(uint64_t key) { return host().registries[key]; }

Registry* registryIfAny(uint64_t key) {
    CustomElementsHost* h = hostIfPresent();
    if (!h) return nullptr;
    const auto it = h->registries.find(key);
    return it == h->registries.end() ? nullptr : &it->second;
}

uint64_t windowKey(const dom::Document* doc) { return doc ? compartmentForDocument(doc)->id : currentCompartmentId(); }

// The registry `id` is for something of `doc`; null for none.
Registry* registryFor(dom::RegistryId id, const dom::Document* doc) {
    if (id == dom::kNullRegistry) return nullptr;
    if (dom::isScopedRegistry(id)) return registryIfAny(scopedKey(id));
    return doc && !doc->hasWindow() ? nullptr : registryIfAny(windowKey(doc));
}

// The one a CustomElementRegistry method is called on.
uint64_t keyOf(Value self) {
    const auto* key = static_cast<const uint64_t*>(g_registryClass.unwrap(self));
    if (!key) ev::throwTypeError("Illegal invocation");
    return *key;
}

Value makeRegistryObject(uint64_t key) {
    return g_registryClass.make(new uint64_t(key), [](void* p) { delete static_cast<uint64_t*>(p); });
}

CustomElementDefRef find(const Registry& reg, const std::string& name) {
    const auto it = reg.byName.find(name);
    return it == reg.byName.end() ? nullptr : it->second;
}

// The name a registered class was defined by, stamped on its PROTOTYPE: how the
// HTMLElement constructor learns which element `new MyElement()` means, since a
// native constructor gets the new object and not new.target. A class that
// extends a registered one inherits the stamp, so the prototype it is found
// through has to be the registered class's own (CustomElementDef::proto).
constexpr const char* kNameMarker = "__bro_ce_name__";

std::string lower(std::string s) {
    for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

bool validName(const std::string& name) {
    static constexpr std::string_view kReserved[] = {
        "annotation-xml", "color-profile", "font-face", "font-face-src",
        "font-face-uri", "font-face-format", "font-face-name", "missing-glyph"};
    if (name.empty() || name[0] < 'a' || name[0] > 'z') return false;
    if (name.find('-') == std::string::npos) return false;
    for (const char c : name) {
        if (c >= 'A' && c <= 'Z') return false;
        if (c == '\0' || c == '/' || c == '>' || c == ' ' || c == '\t' || c == '\n' || c == '\f' || c == '\r') return false;
    }
    return std::find(std::begin(kReserved), std::end(kReserved), name) == std::end(kReserved);
}

Value throwDom(const char* kind, const std::string& why) { return ev::throwValue(hostMakeDomError(kind, why)); }

bool isCallable(Value v) {
    for (int depth = 0; depth < 64 && ev::isObject(v); ++depth) {
        if (ev::isFunction(v)) return true;
        v = ev::proxyTarget(v);
    }
    return false;
}

// Whether `new v` could be: Reflect.construct refuses a newTarget that is not
// a constructor before it runs anything.
bool isConstructor(Value v) {
    if (!isCallable(v)) return false;
    if (!ev::isFunction(v)) return true;  // a proxy: asking would run its traps
    const ev::Persistent ctor(v);
    const ev::Persistent reflect(ev::globalValue("Reflect").value);
    if (!ev::isObject(reflect.get())) return true;
    const ev::Persistent construct(ev::getProperty(reflect.get(), "construct"));
    if (!ev::isFunction(construct.get())) return true;
    const ev::Persistent target(ev::makeFunction([](Value, std::span<const Value>) { return ev::undefined(); }, 0));
    const ev::Persistent none(hostArrayOf(0, [](size_t) { return ev::undefined(); }));
    const Value args[3] = {target.get(), none.get(), ctor.get()};
    return !ev::call(construct.get(), reflect.get(), args).thrown;
}

// WebIDL sequence<DOMString>, from anything iterable.
std::vector<std::string> stringSequence(Value v, const char* what) {
    std::vector<std::string> out;
    if (ev::isUndefined(v)) return out;
    if (!ev::isObject(v)) ev::throwTypeError(std::string("customElements.define: ") + what + " is not iterable");
    const ev::Persistent source(v);
    const ev::Persistent array(ev::globalValue("Array").value);
    const ev::Persistent from(ev::getProperty(array.get(), "from"));
    const Value arg = source.get();
    const ev::CallResult made = ev::call(from.get(), array.get(), std::span<const Value>(&arg, 1));
    if (made.thrown) ev::throwValue(made.value);
    const ev::Persistent list(made.value);
    const auto n = satCast<uint32_t>(ev::toDouble(ev::getProperty(list.get(), "length")));
    for (uint32_t i = 0; i < n; ++i) out.push_back(hostDomString(ev::getElement(list.get(), i)));
    return out;
}

bool contains(const std::vector<std::string>& list, std::string_view what) {
    return std::find(list.begin(), list.end(), what) != list.end();
}

void readCallbacks(CustomElementDef& def, CustomCallback first, CustomCallback last) {
    for (size_t i = static_cast<size_t>(first); i <= static_cast<size_t>(last); ++i) {
        const char* name = customCallbackName(static_cast<CustomCallback>(i));
        const Value fn = ev::getProperty(def.proto.get(), name);
        if (!ev::isUndefined(fn) && !isCallable(fn))
            ev::throwTypeError(std::string("customElements.define: ") + name + " is not a function");
        def.callbacks[i].set(fn);
    }
}

// What define() reads of the class, in the order HTML reads it.
void readClass(CustomElementDef& def) {
    def.proto.set(ev::getProperty(def.ctor.get(), "prototype"));
    if (!ev::isObject(def.proto.get())) ev::throwTypeError("customElements.define: the class's prototype is not an object");
    readCallbacks(def, CustomCallback::Connected, CustomCallback::AttributeChanged);
    if (!ev::isUndefined(def.callbacks[static_cast<size_t>(CustomCallback::AttributeChanged)].get()))
        def.observedAttributes = stringSequence(ev::getProperty(def.ctor.get(), "observedAttributes"), "observedAttributes");
    const std::vector<std::string> disabled =
        stringSequence(ev::getProperty(def.ctor.get(), "disabledFeatures"), "disabledFeatures");
    def.internalsDisabled = contains(disabled, "internals");
    def.shadowDisabled = contains(disabled, "shadow");
    def.formAssociated = ev::toBool(ev::getProperty(def.ctor.get(), "formAssociated"));
    if (def.formAssociated) readCallbacks(def, CustomCallback::FormAssociated, CustomCallback::FormStateRestore);
}

// The prototype of the interface HTML gives elements of that name, or
// undefined when it has none (`extends` may name no such).
Value knownInterface(const std::string& tag) {
    static constexpr std::string_view kUnknown[] = {"bgsound", "blink", "isindex", "multicol", "nextid", "spacer"};
    if (std::find(std::begin(kUnknown), std::end(kUnknown), tag) != std::end(kUnknown)) return ev::undefined();
    dom::Document* doc = currentHostDocument();
    dom::Element* probe = doc ? doc->createElement(tag) : nullptr;
    if (!probe) return ev::undefined();
    const ev::Persistent proto(elementInterfaceProto(probe));
    doc->freeUnlessRetained(probe);
    const Value unknown = ev::getProperty(ev::globalValue("HTMLUnknownElement").value, "prototype");
    return proto.get() == unknown ? ev::undefined() : proto.get();
}

bool inherits(Value object, Value proto) {
    const ev::Persistent wanted(proto);
    ev::Persistent at(object);
    for (int depth = 0; depth < 1000 && ev::isObject(at.get()); ++depth) {
        if (at.get() == wanted.get()) return true;
        at.set(ev::getPrototype(at.get()));
    }
    return false;
}

Value define(Value self, std::span<const Value> a) {
    const uint64_t key = keyOf(self);
    if (a.size() < 2) return ev::throwTypeError("customElements.define: 2 arguments required");
    const ev::Persistent ctor(a[1]);
    const ev::Persistent options(argAt(a, 2));
    const std::string name = hostDomString(a[0]);
    std::string extends;
    if (ev::isObject(options.get())) {
        const Value e = ev::getProperty(options.get(), "extends");
        if (!ev::isUndefined(e)) extends = hostDomString(e);
    }
    if (!isConstructor(ctor.get())) return ev::throwTypeError("customElements.define: the second argument is not a constructor");
    if (!validName(name)) return throwDom("SyntaxError", "customElements.define: '" + name + "' is not a valid custom element name");
    if (find(registryAt(key), name)) return throwDom("NotSupportedError", "customElements.define: '" + name + "' is defined already");
    for (const auto& [other, def] : registryAt(key).byName) {
        if (def->ctor.get() == ctor.get())
            return throwDom("NotSupportedError", "customElements.define: the class defines '" + other + "' already");
    }
    if (!extends.empty() && isScopedKey(key))
        return throwDom("NotSupportedError", "define: a scoped registry takes no `extends`");
    const ev::Persistent base(extends.empty()       ? htmlElementHostClass().prototype()
                              : validName(extends) ? ev::undefined()
                                                   : knownInterface(extends));
    if (ev::isUndefined(base.get()))
        return throwDom("NotSupportedError", "customElements.define: '" + extends + "' may not be extended");
    if (registryAt(key).defining) return throwDom("NotSupportedError", "customElements.define: called while it reads a class");

    const auto def = std::make_shared<CustomElementDef>();
    def->name = name;
    def->localName = extends.empty() ? name : extends;
    def->compartment = currentCompartmentId();
    def->registry = registryIdOf(key);
    def->window = isScopedKey(key) ? 0 : key;
    def->ctor.set(ctor.get());
    def->interfaceProto.set(base.get());
    def->plainInterface = base.get() == htmlElementHostClass().prototype();
    {
        struct Defining {
            uint64_t key;
            ~Defining() { registryAt(key).defining = false; }
        } defining{key};
        registryAt(key).defining = true;
        readClass(*def);
    }

    CustomElementReactions reactions;
    Registry& reg = registryAt(key);
    reg.byName[name] = def;
    reg.extends = reg.extends || def->customizedBuiltin();
    ++host().defined;
    {
        const ev::Persistent marker(ev::fromUtf8(name));
        ev::setProperty(def->proto.get(), kNameMarker, marker.get());
    }
    // What the documents hold of it already, in tree order.
    if (isScopedKey(key)) {
        for (dom::Document* doc : dom::documentsOfRegistry(def->registry))
            if (doc->hasWindow()) enqueueUpgrades(doc->documentElement());
    } else if (dom::Document* doc = key == currentCompartmentId() ? currentHostDocument() : compartmentDocument(key)) {
        enqueueUpgrades(doc->documentElement());
    }
    reactions.finish();

    Registry& now = registryAt(key);
    if (const auto waiting = now.awaited.find(name); waiting != now.awaited.end()) {
        const ev::Persistent promise(waiting->second.get());
        now.awaited.erase(waiting);
        ev::resolvePromise(promise.get(), def->ctor.get());
    }
    return ev::undefined();
}

Value getDefined(Value self, std::span<const Value> a) {
    const uint64_t key = keyOf(self);
    if (a.empty()) return ev::throwTypeError("customElements.get: 1 argument required");
    const CustomElementDefRef def = find(registryAt(key), hostDomString(a[0]));
    return def ? def->ctor.get() : ev::undefined();
}

Value getName(Value self, std::span<const Value> a) {
    const uint64_t key = keyOf(self);
    if (!isCallable(argAt(a, 0))) return ev::throwTypeError("customElements.getName: the argument is not a constructor");
    for (const auto& [name, def] : registryAt(key).byName)
        if (def->ctor.get() == a[0]) return ev::fromUtf8(name);
    return ev::null();
}

Value whenDefined(Value self, std::span<const Value> a) {
    const uint64_t key = keyOf(self);
    if (a.empty()) return ev::throwTypeError("customElements.whenDefined: 1 argument required");
    const std::string name = hostDomString(a[0]);
    const CustomElementDefRef def = find(registryAt(key), name);
    if (!def && validName(name)) {
        Registry& reg = registryAt(key);
        if (const auto it = reg.awaited.find(name); it != reg.awaited.end()) return it->second.get();
        ev::Persistent promise(ev::createPromise());
        registryAt(key).awaited.insert_or_assign(name, promise);
        return promise.get();
    }
    const ev::Persistent promise(ev::createPromise());
    if (def) {
        ev::resolvePromise(promise.get(), def->ctor.get());
    } else {
        const ev::Persistent error(hostMakeDomError(
            "SyntaxError", "customElements.whenDefined: '" + name + "' is not a valid custom element name"));
        ev::rejectPromise(promise.get(), error.get());
    }
    return promise.get();
}

Value upgrade(Value self, std::span<const Value> a) {
    keyOf(self);
    dom::Node* root = hostAnyNodeOf(argAt(a, 0));
    if (!root) return ev::throwTypeError("customElements.upgrade: the argument is not a Node");
    CustomElementReactions reactions;
    enqueueUpgrades(root);
    reactions.finish();
    return ev::undefined();
}

// Gives a tree this registry wherever it has none.
Value initialize(Value self, std::span<const Value> a) {
    const uint64_t key = keyOf(self);
    dom::Document* asDocument = hostDocumentOfValue(argAt(a, 0));
    dom::Node* root = asDocument ? asDocument->documentNode() : hostNodeOf(argAt(a, 0));
    if (!root || (!asDocument && root->nodeType() != dom::NodeType::Element &&
                  root->nodeType() != dom::NodeType::DocumentFragment))
        return ev::throwTypeError("initialize: the argument is not a Document, a DocumentFragment or an Element");
    dom::Document* doc = asDocument ? asDocument : root->document();
    if (auto* shadow = dynamic_cast<dom::ShadowRoot*>(root); shadow && !doc && shadow->host())
        doc = shadow->host()->document();
    if (!isScopedKey(key) && (asDocument || !doc || !doc->hasWindow() || windowKey(doc) != key))
        return throwDom("NotSupportedError", "initialize: a window's registry is for the nodes of its document alone");
    if (asDocument && dom::registryOf(asDocument) == dom::kNullRegistry) dom::setRegistry(asDocument, registryIdOf(key));
    dom::initializeRegistry(root, registryIdOf(key));
    CustomElementReactions reactions;
    enqueueUpgrades(root);
    reactions.finish();
    return ev::undefined();
}

Value constructRegistry(Value self, std::span<const Value>) {
    if (!ev::isObject(self)) return ev::throwTypeError("CustomElementRegistry: `new` is required");
    const ev::Persistent proto(ev::getPrototype(self));
    const uint64_t key = scopedKey(dom::newScopedRegistry());
    ev::Persistent object(makeRegistryObject(key));
    if (ev::isObject(proto.get()) && proto.get() != g_registryClass.prototype())
        object.set(ev::setPrototype(object.get(), proto.get()));
    Registry& made = registryAt(key);
    made.object.set(object.get());
    made.compartment = currentCompartmentId();
    return object.get();
}

// The definitions whose class is being constructed, innermost last.
std::vector<CustomElementDefRef>& activeDefinitions() {
    static thread_local auto* list = new std::vector<CustomElementDefRef>();  // outlives the runtime's own teardown
    return *list;
}

// The definition `new` of a class with the prototype `proto` means: that it is
// constructed as, or its own in the window.
CustomElementDefRef definitionConstructed(Value self, Value proto) {
    const ev::Persistent wanted(proto);
    const auto& active = activeDefinitions();
    for (auto it = active.rbegin(); it != active.rend(); ++it)
        if ((*it)->proto.get() == wanted.get()) return *it;
    const Value marker = ev::getProperty(self, kNameMarker);
    const Registry* reg = ev::isString(marker) ? registryIfAny(currentCompartmentId()) : nullptr;
    if (!reg) return nullptr;
    if (const CustomElementDefRef def = find(*reg, ev::toUtf8(marker)); def && def->proto.get() == wanted.get()) return def;
    // (Another registry's name may have been stamped over this one's.)
    for (const auto& [name, def] : reg->byName)
        if (def->proto.get() == wanted.get()) return def;
    return nullptr;
}

// `el` is what `def`'s constructor makes, its wrapper on the class's prototype.
Value adoptAsCustom(dom::Element* el, const CustomElementDefRef& def, Value proto) {
    const ev::Persistent wantedProto(proto);
    ev::Persistent wrapper(hostElementValue(el));
    wrapper.set(ev::setPrototype(wrapper.get(), wantedProto.get()));
    noteHostElementValue(el, wrapper.get());
    return wrapper.get();
}

Value constructBase(Value newObject, bool builtin) {
    if (!ev::isObject(newObject)) return ev::throwTypeError("Illegal constructor");
    const ev::Persistent self(newObject);
    const ev::Persistent proto(ev::getPrototype(self.get()));
    const CustomElementDefRef def = definitionConstructed(self.get(), proto.get());
    if (!def || proto.get() == htmlElementHostClass().prototype())
        return ev::throwTypeError("Illegal constructor");
    if (def->plainInterface == builtin || !inherits(proto.get(), def->interfaceProto.get()))
        return ev::throwTypeError("Illegal constructor: <" + def->localName + "> does not extend this interface");

    if (!def->constructing.empty()) {
        // An upgrade: the element is there, and may be in the program's hands
        // already, so it becomes the class's instance and stays the same object.
        const ev::Persistent wrapper(def->constructing.back().get());
        dom::Element* el = hostElementOf(wrapper.get());
        if (!el) return ev::throwTypeError("Illegal constructor: the element was constructed already");
        const Value made = adoptAsCustom(el, def, proto.get());
        def->constructing.back().set(ev::undefined());
        return made;
    }

    dom::Document* doc = currentHostDocument();
    dom::Element* el = doc ? doc->createElement(def->localName) : nullptr;
    if (!el) return ev::throwError("new " + def->name + ": there is no document to make it in");
    if (def->registry != dom::kWindowRegistry) dom::setRegistry(el, def->registry);
    if (def->formAssociated) el->ensureInternals().formAssociated = true;
    CustomElementState& st = customStateFor(el);
    st.def = def;
    st.upgraded = true;
    if (def->customizedBuiltin()) st.is = def->name;
    el->setCustomDefined();
    return adoptAsCustom(el, def, proto.get());
}

// `customElements` in the current realm: read-only, and a page may define
// another in its place or delete it.
void registerCustomElementsGlobal(uint64_t key) {
    registerHostGlobalAccessor(
        "customElements",
        [key](Value, std::span<const Value>) -> Value {
            const Registry* reg = registryIfAny(key);
            return reg ? reg->object.get() : ev::undefined();
        },
        nullptr);
}

// Why what a constructor made cannot be createElement's answer, or null.
const char* refusal(const dom::Element* el, const std::string& localName, const dom::Document* doc) {
    if (!el->attributes().empty() || el->hasAttribute("style")) return "it has attributes";
    if (!el->childNodes().empty()) return "it has children";
    if (el->parentNode()) return "it has a parent";
    if (el->document() != doc) return "it is in another document";
    if (el->localName() != localName) return "it has another name";
    return nullptr;
}

}  // namespace

bool customElementsInUse() {
    const CustomElementsHost* h = hostIfPresent();
    return h && h->defined != 0;
}

CustomElementState& customStateFor(dom::Element* el) {
    HostNodeState* st = hostNodeStateFor(el);
    if (!st->custom) st->custom = std::make_shared<CustomElementState>();
    return *st->custom;
}

CustomElementState* customStateIfAny(dom::Element* el) {
    return hostHasNodeState(el) ? hostNodeStateFor(el)->custom.get() : nullptr;
}

CustomElementDefRef customDefinitionFor(dom::Element* el) {
    if (el->ns() != dom::Element::Namespace::HTML) return nullptr;
    if (!customElementsInUse()) return nullptr;
    const Registry* reg = registryFor(dom::registryOf(el), el->document());
    if (!reg) return nullptr;
    const std::string& tag = el->tagName();
    if (tag.find('-') != std::string::npos) {
        const CustomElementDefRef def = find(*reg, lower(tag));
        return def && !def->customizedBuiltin() ? def : nullptr;
    }
    if (!reg->extends) return nullptr;
    const CustomElementState* st = customStateIfAny(el);
    const std::string is = st && !st->is.empty() ? st->is : el->getAttribute("is");
    if (is.empty()) return nullptr;
    const CustomElementDefRef def = find(*reg, is);
    return def && def->customizedBuiltin() && def->localName == lower(tag) ? def : nullptr;
}

bool customDefinitionApplies(const CustomElementDef& def, const dom::Element* el) {
    const dom::RegistryId id = dom::registryOf(el);
    if (id == dom::kNullRegistry) return true;
    return def.registry == id && (id != dom::kWindowRegistry || def.window == windowKey(el->document()));
}

ActiveCustomElement::ActiveCustomElement(const CustomElementDefRef& def) { activeDefinitions().push_back(def); }
ActiveCustomElement::~ActiveCustomElement() { activeDefinitions().pop_back(); }

std::optional<dom::RegistryId> customRegistryOption(Value options, const dom::Document* doc) {
    if (!ev::isObject(options)) return std::nullopt;
    const Value given = ev::getProperty(options, "customElementRegistry");
    if (ev::isUndefined(given)) return std::nullopt;
    if (ev::isNull(given)) return dom::kNullRegistry;
    const auto* key = ev::isObject(given) ? static_cast<const uint64_t*>(g_registryClass.unwrap(given)) : nullptr;
    if (!key) ev::throwTypeError("customElementRegistry: the value is not a CustomElementRegistry");
    if (!isScopedKey(*key) && (!doc || !doc->hasWindow() || windowKey(doc) != *key))
        throwDom("NotSupportedError", "customElementRegistry: the registry is another window's");
    return registryIdOf(*key);
}

Value customRegistryValue(dom::RegistryId id, const dom::Document* doc) {
    const Registry* reg = registryFor(id, doc);
    return reg && ev::isObject(reg->object.get()) ? reg->object.get() : ev::null();
}

Value elementRegistryValue(const dom::Element* el) {
    const dom::RegistryId id = dom::registryOf(el);
    if (id == dom::kWindowRegistry && dom::inTemplateContent(el)) return ev::null();
    return customRegistryValue(id, el->document());
}

const char* customElementRefusesInternals(dom::Element* el) {
    const CustomElementState* st = customStateIfAny(el);
    const CustomElementDefRef def = st && st->def ? st->def : customDefinitionFor(el);
    if (!def || def->customizedBuiltin()) return "the element is not a defined custom element";
    return def->internalsDisabled ? "its class disables internals" : nullptr;
}

Value constructCustomElementBase(Value newObject) { return constructBase(newObject, false); }
Value constructCustomizedBuiltin(Value newObject) { return constructBase(newObject, true); }

bool constructsCustomizedBuiltin(Value newObject) {
    return customElementsInUse() && ev::isObject(newObject) && ev::isString(ev::getProperty(newObject, kNameMarker));
}

Value createCustomElement(dom::Document* doc, const std::string& localName, const std::string& is,
                          dom::RegistryId registry) {
    const Registry* reg = registryFor(registry, doc);
    if (!reg) return ev::undefined();
    if (localName.find('-') == std::string::npos) {
        const CustomElementDefRef def = is.empty() ? nullptr : find(*reg, is);
        if (!def || !def->customizedBuiltin() || def->localName != localName) return ev::undefined();
        dom::Element* el = doc->createElement(localName);
        if (!el) return ev::undefined();
        if (registry != dom::kWindowRegistry) dom::setRegistry(el, registry);
        customStateFor(el).is = is;
        const ev::Persistent wrapper(hostElementValue(el));
        upgradeCustomElementNow(el, def);
        return wrapper.get();
    }

    const CustomElementDefRef def = find(*reg, localName);
    if (!def || def->customizedBuiltin()) return ev::undefined();
    ev::CallResult made = ev::catchThrow([&]() -> Value {
        const CompartmentScope scope(compartmentById(def->compartment));
        const CustomReactionBarrier barrier;
        const ActiveCustomElement active(def);
        const ev::CallResult r = ev::construct(def->ctor.get(), {});
        if (r.thrown) return ev::throwValue(r.value);
        const ev::Persistent result(r.value);
        const dom::Element* el = hostElementOf(result.get());
        if (!el || el->ns() != dom::Element::Namespace::HTML)
            return ev::throwTypeError("the constructor of <" + localName + "> did not answer an HTMLElement");
        if (const char* why = refusal(el, localName, doc))
            return throwDom("NotSupportedError", "the constructor of <" + localName + "> made an element createElement cannot answer: " + why);
        return result.get();
    });
    if (!made.thrown) return made.value;

    const ev::Persistent error(made.value);
    reportBronzeError("customElements", error.get());
    dom::Element* el = doc->createElement(localName);
    if (!el) return ev::undefined();
    if (registry != dom::kWindowRegistry) dom::setRegistry(el, registry);
    customStateFor(el).failed = true;
    const ev::Persistent unknown(ev::getProperty(ev::globalValue("HTMLUnknownElement").value, "prototype"));
    ev::Persistent wrapper(hostElementValue(el));
    if (ev::isObject(unknown.get())) {
        wrapper.set(ev::setPrototype(wrapper.get(), unknown.get()));
        noteHostElementValue(el, wrapper.get());
    }
    return wrapper.get();
}

void installCustomElementsGlobals() {
    if (firstInRealm(&g_registryClass)) {
        g_registryClass.install(
            "CustomElementRegistry", 0, constructRegistry,
            [](ObjectBuilder& b) {
                b.def("initialize", 1, initialize);
                b.def("define", 2, define);
                b.def("get", 1, getDefined);
                b.def("getName", 1, getName);
                b.def("whenDefined", 1, whenDefined);
                b.def("upgrade", 1, upgrade);
            });
    }
    dom::Element::setCustomAttributeHook(&onCustomAttributeWritten);
    const uint64_t key = currentCompartmentId();
    const ev::Persistent object(makeRegistryObject(key));
    Registry& own = registryAt(key);
    own.object.set(object.get());
    own.compartment = key;
    registerCustomElementsGlobal(key);
}

void clearCustomElementsForCompartment(uint64_t compartmentId) {
    CustomElementsHost* h = hostIfPresent();
    if (!h) return;
    // (Its own, and the scoped ones its code made.)
    std::erase_if(h->registries, [h, compartmentId](const auto& entry) {
        if (entry.second.compartment != compartmentId) return false;
        h->defined -= entry.second.byName.size();
        return true;
    });
}

void resetCustomElementsRegistry() {
    CustomElementsHost* h = hostIfPresent();
    if (!h) return;
    std::erase_if(h->registries, [](const auto& entry) { return isScopedKey(entry.first); });
    for (auto& [key, reg] : h->registries) {
        // The window keeps its registry, with nothing defined.
        reg.byName.clear();
        reg.awaited.clear();
        reg.extends = false;
    }
    h->defined = 0;
    // The page may have put something else in its place.
    if (const uint64_t key = currentCompartmentId(); registryIfAny(key)) registerCustomElementsGlobal(key);
}

}  // namespace bro::bronze_host
