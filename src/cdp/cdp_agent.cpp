// The realms' agents: a script of the endpoint's own in each document's realm
// (agent_runtime_js.cpp and its kin), which answers what is about values and
// nodes. JSON text goes in and out: the agent parses a call's message itself
// and hands back its result as text, so nothing here walks a JS object.
//
// An agent is installed with the realm's globals, before any script of the
// page: what the page logs or fetches first is seen. It holds the objects and
// nodes clients were given, and lets go of them when the page goes.

#include "cdp/agent_js.h"
#include "cdp/cdp_host.h"

#include "bronze_host/eval_jit.h"
#include "bronze_host/host_compartment.h"
#include "bronze_host/host_element.h"
#include "bronze_host/host_permission_status.h"
#include "bronze_host/host_runtime.h"
#include "a11y/a11y_bridge.h"
#include "css/properties.h"
#include "dom/document.h"
#include "dom/element.h"
#include "dom/element_geometry.h"
#include "dom/event.h"
#include "dom/event_dispatch.h"
#include "dom/forced_state.h"
#include "embed/embed.h"
#include "engine/engine.h"
#include "eval/eval.h"
#include "util/log.h"
#include "util/string_utils.h"

#include <algorithm>
#include <cstdlib>
#include <span>

namespace bro::cdp {

namespace ev = bronze::embed;
namespace bh = bro::bronze_host;
using bronze::Value;

struct Host::Agent {
    ev::Persistent object;
};

namespace {

std::string textAt(std::span<const Value> a, size_t i) {
    return i < a.size() && ev::isString(a[i]) ? ev::toUtf8(a[i]) : std::string();
}

double numberAt(std::span<const Value> a, size_t i) {
    return i < a.size() && ev::isNumber(a[i]) ? ev::toDouble(a[i]) : 0.0;
}

// The bytes of a typed array or an ArrayBuffer, or a string's UTF-8.
std::string bytesAt(std::span<const Value> a, size_t i) {
    if (i >= a.size()) return {};
    if (ev::isString(a[i])) return ev::toUtf8(a[i]);
    if (const ev::TypedArrayInfo t = ev::typedArrayInfo(a[i]))
        return std::string(reinterpret_cast<const char*>(t.data), t.byteLength);
    if (const ev::ArrayBufferInfo b = ev::arrayBufferInfo(a[i]))
        return std::string(reinterpret_cast<const char*>(b.data), b.byteLength);
    return {};
}

// "12|SESSION": a session as an agent holds it.
std::string sessionKey(uint64_t conn, const std::string& id) { return std::to_string(conn) + "|" + id; }

void define(const ev::Persistent& on, const char* name, uint32_t arity, ev::NativeFn fn) {
    const ev::Persistent f(ev::makeFunction(std::move(fn), arity, name));
    ev::setProperty(on.get(), name, f.get());
}

// CDP's accessibility properties of `el`, as {role, name, description, value,
// states: {...}}; empty when the tree has no node for it.
std::string axJson(engine::Engine& engine, dom::Element* el) {
    using broa11y::State;
    a11y::AccessibilityBridge* bridge = engine.a11yBridge();
    const broa11y::Node* node = bridge && el ? bridge->nodeForElement(el) : nullptr;
    if (!node) return {};
    return object([&](JsonOut& j) {
        j.key("role").string(broa11y::role_to_string(node->role()));
        j.key("name").string(node->name()).key("description").string(node->description());
        j.key("text").string(node->text());
        if (node->value()) {
            j.key("range").beginObject().key("now").raw(number(node->value()->current));
            j.key("min").raw(number(node->value()->minimum)).key("max").raw(number(node->value()->maximum)).endObject();
        }
        j.key("states").beginArray();
        const std::pair<State, const char*> states[] = {
            {State::Focused, "focused"},     {State::Focusable, "focusable"},
            {State::Selected, "selected"},   {State::Expanded, "expanded"},
            {State::Collapsed, "collapsed"}, {State::Disabled, "disabled"},
            {State::ReadOnly, "readonly"},   {State::Checked, "checked"},
            {State::Modal, "modal"},         {State::MultiSelectable, "multiselectable"},
            {State::Indeterminate, "mixed"}, {State::Required, "required"},
            {State::Invalid, "invalid"},     {State::MultiLine, "multiline"},
            {State::Editable, "editable"},   {State::HasPopup, "hasPopup"}};
        for (const auto& [state, name] : states)
            if (node->has_state(state)) j.string(name);
        j.endArray();
    });
}

// Where the document of compartment `c` starts on the page, in the main
// frame's client coordinates: the content boxes of the frames that hold it.
void frameOffset(const bh::Compartment* c, float& x, float& y) {
    x = y = 0;
    for (; c && c->id != 0 && c->hostElement; c = c->parent) {
        const dom::AbsoluteRect box = dom::absoluteContentBox(c->hostElement);
        x += box.x;
        y += box.y - bh::viewportScrollOf(c->hostElement);
    }
}

// <input type=file>: the files a person would have picked.
void setFiles(dom::Element* el, std::vector<std::string> paths) {
    dom::ElementHandle field(el->document(), el);
    el->setSelectedFiles(std::move(paths));
    dom::InputEvent input("input");
    input.setIsTrusted(true);
    dom::dispatchDomEvent(el, input);
    el = field.get();
    if (!el) return;
    dom::Event change("change", true, false);
    change.setIsTrusted(true);
    dom::dispatchDomEvent(el, change);
}

}  // namespace

// What an agent may ask of the engine: `native` in its script.
struct AgentNatives {
    static Value make(uint64_t comp) {
        const ev::Persistent native(ev::createObject());
        // run(source, name): [thrown, value], in this realm. Nothing is
        // logged or counted against the page.
        define(native, "run", 2, [comp](Value, std::span<const Value> a) -> Value {
            const std::string source = textAt(a, 0), name = textAt(a, 1);
            const auto goal = a.size() > 2 && ev::toBool(a[2]) ? bh::ScriptGoal::Module : bh::ScriptGoal::Unit;
            ev::CallResult r;
            if (!evaluatePaused(comp, source, r))
                r = bh::evalScriptJitResult(Host::get().engine(), source, name.empty() ? "<devtools>" : name, nullptr,
                                            false, goal);
            const ev::Persistent value(r.value);
            const ev::Persistent out(ev::makeArray(2));
            ev::setElement(out.get(), 0, ev::fromBool(r.thrown));
            ev::setElement(out.get(), 1, value.get());
            return out.get();
        });
        define(native, "paused", 0,
               [](Value, std::span<const Value>) -> Value { return ev::fromBool(debuggerPaused()); });
        define(native, "hasAwait", 1, [](Value, std::span<const Value> a) -> Value {
            return ev::fromBool(bh::hasAwaitStmt(textAt(a, 0)));
        });
        define(native, "reply", 2, [](Value, std::span<const Value> a) -> Value {
            Host::get().agentReply(static_cast<uint64_t>(numberAt(a, 0)), true, 0, textAt(a, 1));
            return ev::undefined();
        });
        define(native, "fail", 3, [](Value, std::span<const Value> a) -> Value {
            Host::get().agentReply(static_cast<uint64_t>(numberAt(a, 0)), false, static_cast<int>(numberAt(a, 1)),
                                   textAt(a, 2));
            return ev::undefined();
        });
        // event(method, json, session): to every session of the page with the
        // domain enabled, or to the one named.
        define(native, "event", 3, [comp](Value, std::span<const Value> a) -> Value {
            Host& h = Host::get();
            const std::string method = textAt(a, 0), json = textAt(a, 1), to = textAt(a, 2);
            if (to.empty()) {
                h.eventAt(h.targetOf(comp), method, json);
            } else if (const size_t bar = to.find('|'); bar != std::string::npos) {
                if (const Session* s = h.session(std::strtoull(to.c_str(), nullptr, 10), to.substr(bar + 1)))
                    h.eventTo(*s, method, json);
            }
            return ev::undefined();
        });
        define(native, "newNode", 0, [comp](Value, std::span<const Value>) -> Value {
            Host& h = Host::get();
            const uint32_t id = h.nextNode_++;
            h.nodeOwner_[id] = comp;
            return ev::fromDouble(id);
        });
        define(native, "contextOf", 1, [comp](Value, std::span<const Value> a) -> Value {
            const Context* c = Host::get().contextNamed(comp, textAt(a, 0));
            if (!c) c = Host::get().contextNamed(comp, {});
            return ev::fromDouble(c ? c->id : 0);
        });
        // The binding `name` was called: from the world it was last added to.
        define(native, "binding", 2, [comp](Value, std::span<const Value> a) -> Value {
            Host& h = Host::get();
            const std::string name = textAt(a, 0), payload = textAt(a, 1);
            for (const Host::Binding& b : h.bindings) {
                if (b.name != name) continue;
                const Context* c = h.contextNamed(comp, b.world);
                if (!c) c = h.contextNamed(comp, {});
                h.eventAt(h.targetOf(comp), "Runtime.bindingCalled", object([&](JsonOut& j) {
                    j.key("name").string(name).key("payload").string(payload);
                    j.key("executionContextId").integer(c ? c->id : 0);
                }));
                break;
            }
            return ev::undefined();
        });
        define(native, "frameOf", 1, [](Value, std::span<const Value> a) -> Value {
            const dom::Element* el = a.empty() ? nullptr : bh::hostElementOf(a[0]);
            if (el)
                for (const Frame& f : Host::get().frames())
                    if (f.host == el) return ev::fromUtf8(f.id);
            return ev::null();
        });
        define(native, "frameOffset", 0, [comp](Value, std::span<const Value>) -> Value {
            float x = 0, y = 0;
            frameOffset(bh::compartmentById(comp), x, y);
            const ev::Persistent out(ev::makeArray(2));
            ev::setElement(out.get(), 0, ev::fromDouble(x));
            ev::setElement(out.get(), 1, ev::fromDouble(y));
            return out.get();
        });
        define(native, "reveal", 1, [](Value, std::span<const Value> a) -> Value {
            if (dom::Element* el = a.empty() ? nullptr : bh::hostElementOf(a[0])) {
                Host::get().engine().flushLayoutForRead(el->document());
                bh::hostRevealElement(el);
            }
            return ev::undefined();
        });
        // force(el, states): the pseudo-classes it matches whatever happens
        // (dom::ForcedState). What is under it and beside it may match by it.
        define(native, "force", 2, [](Value, std::span<const Value> a) -> Value {
            dom::Element* el = a.empty() ? nullptr : bh::hostElementOf(a[0]);
            if (!el) return ev::undefined();
            dom::setForcedStates(el, el->nodeId(), static_cast<uint8_t>(numberAt(a, 1)));
            dom::Element* parent = el->parentElement();
            (parent ? parent : el)->markPaintDirty();
            if (el->document()) el->document()->invalidateHasAround(el, /*includeSelf=*/false);
            Host::get().engine().requestPresent();
            return ev::undefined();
        });
        define(native, "axSync", 0,[](Value, std::span<const Value>) -> Value {
            engine::Engine& e = Host::get().engine();
            if (e.document()) e.flushLayoutForRead(e.document());
            if (e.a11yBridge()) e.a11yBridge()->updateTree();
            return ev::undefined();
        });
        define(native, "ax", 1, [](Value, std::span<const Value> a) -> Value {
            const std::string json =
                a.empty() ? std::string() : axJson(Host::get().engine(), bh::hostElementOf(a[0]));
            return json.empty() ? ev::null() : ev::fromUtf8(json);
        });
        define(native, "base64", 1, [](Value, std::span<const Value> a) -> Value {
            const std::string bytes = bytesAt(a, 0);
            return ev::fromUtf8(util::base64Encode(reinterpret_cast<const uint8_t*>(bytes.data()), bytes.size()));
        });
        define(native, "bytes", 1, [](Value, std::span<const Value> a) -> Value {
            const std::vector<uint8_t> bytes = util::base64Decode(textAt(a, 0));
            const ev::Persistent out(ev::createTypedArray(ev::elements::Uint8, static_cast<uint32_t>(bytes.size())));
            if (!bytes.empty()) ev::fillTypedArray(out.get(), std::span<const uint8_t>(bytes));
            return out.get();
        });
        // stream(bytes): IO.read's handle of them.
        define(native, "stream", 1, [](Value, std::span<const Value> a) -> Value {
            return ev::fromUtf8(openStream(bytesAt(a, 0), true));
        });
        // setFiles(input, "path\npath")
        define(native, "setFiles", 2, [](Value, std::span<const Value> a) -> Value {
            dom::Element* el = a.empty() ? nullptr : bh::hostElementOf(a[0]);
            if (!el) return ev::fromBool(false);
            std::vector<std::string> paths;
            const std::string list = textAt(a, 1);
            for (size_t at = 0; at < list.size();) {
                const size_t end = std::min(list.find('\n', at), list.size());
                if (end > at) paths.push_back(list.substr(at, end - at));
                at = end + 1;
            }
            setFiles(el, std::move(paths));
            return ev::fromBool(true);
        });
        // Every CSS property there is, for the computed style (whose own list
        // of them is empty).
        define(native, "cssNames", 0, [](Value, std::span<const Value>) -> Value {
            JsonOut j;
            j.beginArray();
            for (const auto& def : htmlayout::css::knownProperties()) j.string(def.name);
            j.endArray();
            return ev::fromUtf8(j.str());
        });
        // longhands(name, value): what a shorthand sets, as [{name, value}];
        // none for a property that is no shorthand, or a value it does not take.
        define(native, "longhands", 2, [](Value, std::span<const Value> a) -> Value {
            namespace css = htmlayout::css;
            std::string name = textAt(a, 0);
            if (const std::string_view now = css::aliasedProperty(name); !now.empty()) name = std::string(now);
            JsonOut j;
            j.beginArray();
            if (css::isShorthandProperty(name))
                for (const css::ExpandedDecl& d : css::expandShorthand(name, textAt(a, 1)))
                    if (d.property != name)
                        j.beginObject().key("name").string(d.property).key("value").string(d.value).endObject();
            j.endArray();
            return ev::fromUtf8(j.str());
        });
        define(native, "inFlight", 1,[](Value, std::span<const Value> a) -> Value {
            Host::get().fetchInFlight(static_cast<int>(numberAt(a, 0)));
            return ev::undefined();
        });
        define(native, "now", 0,
               [](Value, std::span<const Value>) -> Value { return ev::fromDouble(monotonicSeconds()); });
        define(native, "wall", 0,
               [](Value, std::span<const Value>) -> Value { return ev::fromDouble(epochSeconds()); });
        ev::setProperty(native.get(), "compartment", ev::fromDouble(static_cast<double>(comp)));
        return native.get();
    }

    // agent.fn(...args): false when there is none, or it threw (logged).
    static bool call(uint64_t comp, const char* fn, const std::vector<ev::Persistent>& args,
                     ev::Persistent* result = nullptr) {
        Host& h = Host::get();
        const auto it = h.agents_.find(comp);
        if (it == h.agents_.end()) return false;
        const ev::Persistent self(it->second->object);  // the call may drop the agent
        const ev::Persistent f(ev::getProperty(self.get(), fn));
        if (!ev::isFunction(f.get())) return false;
        std::vector<Value> values;
        for (const ev::Persistent& p : args) values.push_back(p.get());
        const ev::CallResult r = ev::call(f.get(), self.get(), std::span<const Value>(values));
        const ev::Persistent value(r.value);
        if (r.thrown) {
            LOG_ERROR("DevTools: the agent's %s threw: %s", fn, bh::thrownValueText(value.get()).c_str());
            return false;
        }
        if (result) result->set(value.get());
        return true;
    }
};

// These two need Agent whole.
Host::Host() = default;

void Host::shutdown() {
    epoch_.fetch_add(1, std::memory_order_acq_rel);
    waitScreenshotEncodes();
    shutdownScreencasts();
    server_.stop();
    held_.clear();
    sessions_.clear();
    syncInterception(*this);  // nobody is left to answer: what waits goes on
    waiting_.clear();
    waitingAt_.clear();
    agents_.clear();
    nodeOwner_.clear();
    contextsShutdown();
    engine_ = nullptr;
}

void Host::realmReady(engine::Engine& engine, bh::Compartment& c) {
    // A system panel is no part of a page.
    if (c.kind != bh::CompartmentKind::App && c.kind != bh::CompartmentKind::Frame &&
        c.kind != bh::CompartmentKind::AppView && c.kind != bh::CompartmentKind::Window)
        return;
    engine_ = &engine;
    const uint64_t comp = c.id;
    bronze::eval::EvalOptions opts;
    opts.filename = "<devtools agent>";
    opts.hostGlobals = ev::hostGlobalNames();
    bh::applyCodeCacheOptions(opts);
    auto compiled = bronze::eval::compileScript(agentSource(), opts);
    const ev::CallResult made = bronze::eval::runCompiledScript(std::move(compiled), opts);
    const ev::Persistent factory(made.value);
    if (made.thrown || !ev::isFunction(factory.get())) {
        LOG_ERROR("DevTools: the agent did not compile: %s", bh::thrownValueText(factory.get()).c_str());
        return;
    }
    const ev::Persistent native(AgentNatives::make(comp));
    const Value arg = native.get();
    const ev::CallResult r = ev::call(factory.get(), ev::undefined(), std::span<const Value>(&arg, 1));
    const ev::Persistent agent(r.value);
    if (r.thrown || !ev::isObject(agent.get())) {
        LOG_ERROR("DevTools: the agent did not start: %s", bh::thrownValueText(agent.get()).c_str());
        return;
    }
    auto entry = std::make_unique<Agent>();
    entry->object.set(agent.get());
    agents_[comp] = std::move(entry);

    // The page's fetch(), and what its WebSockets are made of, go through the
    // agent's, which pass everything on untouched while no client listens.
    // Host globals like those they stand for, so a reload keeps them.
    for (const char* name : {"fetch", "__brokit_ws_connect", "__brokit_ws_recv", "__brokit_ws_send"}) {
        const ev::Persistent fn(ev::getProperty(agent.get(), name));
        if (ev::isFunction(fn.get())) ev::registerGlobal(name, fn.get());
    }

    if (comp == 0) return;
    c.teardownHooks.push_back([comp] { Host::get().dropRealm(comp, "Execution context was destroyed."); });
    if (c.kind == bh::CompartmentKind::Window) windowReady(c);
    if (!serving()) return;
    // Before the document's own scripts, as the page's have it.
    syncAgents();
    installBindings(comp);
    runNewDocumentScripts(comp);
}

void Host::dropRealm(uint64_t comp, const char* why) {
    for (auto it = waitingAt_.begin(); it != waitingAt_.end();) {
        if (it->second != comp) {
            ++it;
            continue;
        }
        if (auto call = waiting_.find(it->first); call != waiting_.end()) {
            fail(call->second, kServerError, why);
            waiting_.erase(call);
        }
        it = waitingAt_.erase(it);
    }
    agents_.erase(comp);
    bh::overridePermissionStatus(comp, "geolocation", {});
    std::erase_if(nodeOwner_, [&](const auto& e) { return e.second == comp; });
}

void Host::toAgent(uint64_t comp, const CallPtr& call) {
    bh::Compartment* c = bh::compartmentById(comp);
    bh::CompartmentScope scope(c);
    if (!c || !scope.entered() || !hasAgent(comp))
        return fail(call, kServerError, "Cannot find context with specified id");
    const uint64_t key = nextKey_++;
    waiting_[key] = call;
    waitingAt_[key] = comp;
    const bool ok = AgentNatives::call(comp, "dispatch",
                                       {ev::Persistent(ev::fromDouble(static_cast<double>(key))),
                                        ev::Persistent(ev::fromUtf8(sessionKey(call->conn, call->session))),
                                        ev::Persistent(ev::fromUtf8(call->text))});
    if (!ok) agentReply(key, false, kServerError, "Internal error");
    // A promise already settled answers now, not a frame later; never in the
    // middle of a paused statement, whose own come after it.
    if (!debuggerPaused() && ev::microtasksPending()) ev::drainMicrotasks();
}

bool Host::callAgent(uint64_t comp, const char* fn, const std::vector<ev::Persistent>& args, ev::Persistent* result) {
    return AgentNatives::call(comp, fn, args, result);
}

void Host::agentReply(uint64_t key, bool ok, int code, std::string text) {
    const auto it = waiting_.find(key);
    if (it == waiting_.end()) return;
    const CallPtr call = it->second;
    waiting_.erase(it);
    waitingAt_.erase(key);
    if (ok) reply(call, text);
    else fail(call, code ? code : kServerError, text);
}

bool Host::tellAgent(uint64_t comp, const char* fn, const std::string& json, const std::string& extra) {
    bh::Compartment* c = bh::compartmentById(comp);
    bh::CompartmentScope scope(c);
    if (!c || !scope.entered()) return false;
    return AgentNatives::call(comp, fn, {ev::Persistent(ev::fromUtf8(json)), ev::Persistent(ev::fromUtf8(extra))});
}

void Host::tellAgents(const char* fn, const std::string& json) {
    std::vector<uint64_t> comps;
    for (const auto& [comp, agent] : agents_) comps.push_back(comp);
    for (uint64_t comp : comps) tellAgent(comp, fn, json);
}

void Host::syncAgents() {
    syncInterception(*this);
    std::vector<uint64_t> comps;
    for (const auto& [comp, agent] : agents_) comps.push_back(comp);
    for (uint64_t comp : comps) {
        const std::string page = targetOf(comp);
        const auto set = networkAt.find(page);
        const PageNetwork net = set == networkAt.end() ? PageNetwork{} : set->second;
        tellAgent(comp, "configure", object([&](JsonOut& j) {
            j.key("runtime").boolean(enabledAt(page, "Runtime")).key("dom").boolean(enabledAt(page, "DOM"));
            j.key("css").boolean(enabledAt(page, "CSS")).key("network").boolean(enabledAt(page, "Network"));
            j.key("fetch").raw(fetchPatternsOf(page));
            j.key("headers").raw(net.headers).key("offline").boolean(net.offline);
            j.key("latency").raw(number(net.latency)).key("down").raw(number(net.down)).key("up").raw(number(net.up));
            j.key("blocked").beginArray();
            for (const std::string& pattern : blockedOf(page)) j.string(pattern);
            j.endArray();
            j.key("geolocation").raw(geolocationOf(*this, page));
        }));
        syncPermissions(*this, comp);
    }
}

void Host::syncAgentContexts() {
    for (const Frame& f : frames_) {
        tellAgent(f.comp, "setFrame", object([&](JsonOut& j) {
            j.key("frameId").string(f.id).key("loaderId").string(f.loaderId).key("url").string(f.url);
        }));
    }
}

bool Host::compartmentOf(const CallPtr& call, uint64_t& comp, std::string& why) {
    comp = 0;
    auto ofPrefixed = [&](const std::string& id) {
        const size_t dot = id.find('.');
        if (dot == std::string::npos || id.find_first_not_of("0123456789") != dot) return false;
        comp = std::strtoull(id.c_str(), nullptr, 10);
        return hasAgent(comp);
    };
    for (const char* name : {"objectId", "promiseObjectId"}) {
        const std::string id = call->str(name);
        if (id.empty()) continue;
        if (ofPrefixed(id)) return true;
        return why = "Could not find object with given id", false;
    }
    for (const char* name : {"executionContextId", "contextId"}) {
        if (!call->param(name).isNumber()) continue;
        if (const Context* c = context(call->integer(name))) return comp = c->comp, true;
        return why = "Cannot find context with specified id", false;
    }
    if (const std::string id = call->str("uniqueContextId"); !id.empty()) {
        for (const Context& c : contexts_)
            if (c.uniqueId == id) return comp = c.comp, true;
        return why = "uniqueContextId not found", false;
    }
    for (const char* name : {"nodeId", "backendNodeId"}) {
        if (!call->param(name).isNumber() || call->num(name) == 0) continue;
        const auto it = nodeOwner_.find(static_cast<uint32_t>(std::max(0, call->integer(name))));
        if (it != nodeOwner_.end()) return comp = it->second, true;
        return why = "Could not find node with given id", false;
    }
    for (const char* name : {"styleSheetId", "requestId"}) {
        if (const std::string id = call->str(name); !id.empty() && ofPrefixed(id)) return true;
    }
    if (const std::string id = call->str("frameId"); !id.empty()) {
        if (const Frame* f = frameById(id)) return comp = f->comp, true;
        return why = "Frame with the given id was not found.", false;
    }
    const WindowPage* window = windowOf(call);
    comp = window ? window->comp : 0;
    return true;
}

dom::Element* Host::elementOf(const CallPtr& call) {
    uint64_t comp = 0;
    std::string why;
    if (!compartmentOf(call, comp, why)) return nullptr;
    bh::Compartment* c = bh::compartmentById(comp);
    bh::CompartmentScope scope(c);
    if (!c || !scope.entered()) return nullptr;
    ev::Persistent element;
    if (!AgentNatives::call(comp, "element", {ev::Persistent(ev::fromUtf8(call->text))}, &element)) return nullptr;
    return bh::hostElementOf(element.get());
}

void Host::exceptionThrown(Value thrown, bool rejection) {
    if (!bh::onPageRealmThread()) return;
    const ev::Persistent value(thrown);
    AgentNatives::call(bh::currentCompartmentId(), "exception", {value, ev::Persistent(ev::fromBool(rejection))});
}

void Host::installBindings(uint64_t comp) {
    for (const Binding& b : bindings) tellAgent(comp, "addBinding", b.name);
}

void Host::runNewDocumentScripts(uint64_t comp) {
    const std::vector<NewDocumentScript> scripts = newDocumentScripts;
    const std::string page = targetOf(comp);
    for (const NewDocumentScript& s : scripts)
        if (!s.source.empty() && s.target == page) tellAgent(comp, "runScript", s.source, "<new document script " + s.id + ">");
}

// ---------------------------------------------------------------------------
// The methods the agents answer
// ---------------------------------------------------------------------------

namespace {

// `domain`.enable: from now on its events reach this session. `replay`: each
// agent then sends the session what it already holds.
void enableDomain(Host& h, const std::string& domain, bool replay) {
    h.on(domain + ".enable", [domain, replay](Host& h, const CallPtr& c) {
        Session* s = h.sessionOf(c);
        const bool first = s->domains.insert(domain).second;
        h.syncAgents();
        const std::string page = h.pageOf(c);
        if (domain == "Runtime" && first)
            for (const Context& ctx : h.contexts())
                if (h.targetOf(ctx.comp) == page)
                    h.eventTo(*s, "Runtime.executionContextCreated", "{\"context\":" + h.contextJson(ctx) + "}");
        if (replay && first) {
            std::vector<uint64_t> comps;
            for (const bh::Compartment* held : bh::allCompartments())
                if (h.hasAgent(held->id) && h.targetOf(held->id) == page) comps.push_back(held->id);
            const std::string what = object([&](JsonOut& j) {
                j.key("domain").string(domain).key("session").string(sessionKey(c->conn, c->session));
            });
            for (uint64_t comp : comps) h.tellAgent(comp, "replay", what);
        }
        h.reply(c);
    });
    h.on(domain + ".disable", [domain](Host& h, const CallPtr& c) {
        h.sessionOf(c)->domains.erase(domain);
        h.syncAgents();
        h.reply(c);
    });
}

void addBinding(Host& h, const CallPtr& c) {
    Host::Binding b;
    b.name = c->str("name");
    b.world = c->str("executionContextName");
    if (b.name.empty()) return h.fail(c, kInvalidParams, "Invalid parameters");
    if (c->param("executionContextId").isNumber()) {
        const Context* ctx = h.context(c->integer("executionContextId"));
        if (!ctx) return h.fail(c, kServerError, "Cannot find execution context with given executionContextId");
        b.world = ctx->world;
    }
    std::erase_if(h.bindings, [&](const Host::Binding& o) { return o.name == b.name; });
    h.bindings.push_back(b);
    h.tellAgents("addBinding", b.name);
    h.reply(c);
}

// The element a frame is shown in, as a node of the document that holds it.
void getFrameOwner(Host& h, const CallPtr& c) {
    const Frame* f = h.frameById(c->str("frameId"));
    if (!f) return h.fail(c, kServerError, "Frame with the given id was not found.");
    const bh::Compartment* comp = bh::compartmentById(f->comp);
    if (!comp || !comp->hostElement || !comp->parent)
        return h.fail(c, kServerError, "Frame with the given id does not belong to the target.");
    bh::Compartment* parent = comp->parent;
    dom::Element* el = comp->hostElement;
    bh::CompartmentScope scope(parent);
    ev::Persistent id;
    if (!scope.entered() || !AgentNatives::call(parent->id, "nodeIdOf", {ev::Persistent(bh::hostElementValue(el))}, &id))
        return h.fail(c, kServerError, "Frame with the given id was not found.");
    const std::string n = number(ev::toDouble(id.get()));
    h.reply(c, "{\"backendNodeId\":" + n + ",\"nodeId\":" + n + "}");
}

}  // namespace

void registerAgentMethods(Host& h) {
    enableDomain(h, "Runtime", true);
    enableDomain(h, "DOM", false);
    enableDomain(h, "CSS", true);
    enableDomain(h, "Accessibility", false);
    enableDomain(h, "Network", false);
    enableDomain(h, "Log", false);
    enableDomain(h, "Console", false);

    h.accept({"Runtime.runIfWaitingForDebugger", "Runtime.setAsyncCallStackDepth",
              "Runtime.setCustomObjectFormatterEnabled", "Runtime.setMaxCallStackSizeToCapture", "Log.clear",
              "Log.startViolationsReport", "Log.stopViolationsReport", "Console.clearMessages",
              "DOM.markUndoableState", "DOM.setInspectedNode"});
    h.forward({"Runtime.evaluate", "Runtime.callFunctionOn", "Runtime.getProperties", "Runtime.releaseObject",
               "Runtime.awaitPromise"});
    // An object group is a client's own name for what it was given, whichever
    // frames that came from.
    h.on("Runtime.releaseObjectGroup", [](Host& h, const CallPtr& c) {
        h.tellAgents("releaseGroup", c->str("objectGroup"));
        h.reply(c);
    });
    h.on("Runtime.discardConsoleEntries", [](Host& h, const CallPtr& c) {
        h.tellAgents("clearConsole", "{}");
        h.reply(c);
    });
    h.on("Runtime.addBinding", addBinding);
    h.on("Runtime.removeBinding", [](Host& h, const CallPtr& c) {
        std::erase_if(h.bindings, [&](const Host::Binding& b) { return b.name == c->str("name"); });
        h.reply(c);
    });
    h.on("Runtime.getIsolateId", [](Host& h, const CallPtr& c) { h.reply(c, "{\"id\":\"bro\"}"); });
    h.on("Runtime.globalLexicalScopeNames", [](Host& h, const CallPtr& c) { h.reply(c, "{\"names\":[]}"); });

    h.on("DOM.getFrameOwner", getFrameOwner);
    h.forward({"DOM.getDocument", "DOM.getFlattenedDocument", "DOM.describeNode", "DOM.requestChildNodes",
               "DOM.resolveNode", "DOM.requestNode", "DOM.querySelector", "DOM.querySelectorAll",
               "DOM.getOuterHTML", "DOM.setOuterHTML", "DOM.getAttributes", "DOM.setAttributeValue",
               "DOM.setAttributesAsText", "DOM.removeAttribute", "DOM.setNodeValue", "DOM.removeNode", "DOM.moveTo",
               "DOM.focus", "DOM.getBoxModel", "DOM.getContentQuads", "DOM.scrollIntoViewIfNeeded",
               "DOM.getNodeForLocation", "DOM.performSearch", "DOM.getSearchResults", "DOM.discardSearchResults",
               "DOM.setFileInputFiles", "DOM.pushNodesByBackendIdsToFrontend", "DOM.collectClassNamesFromSubtree"});
    h.forward({"Network.loadNetworkResource"});
    h.forward({"CSS.getComputedStyleForNode", "CSS.getMatchedStylesForNode", "CSS.getInlineStylesForNode",
               "CSS.getLayersForNode", "CSS.getStyleSheetText", "CSS.setStyleSheetText", "CSS.setRuleSelector",
               "CSS.setKeyframeKey", "CSS.setMediaText", "CSS.setContainerQueryText", "CSS.setSupportsText",
               "CSS.setScopeText", "CSS.addRule", "CSS.createStyleSheet", "CSS.setEffectivePropertyValueForNode",
               "CSS.collectClassNames", "CSS.getLocationForSelector", "CSS.getMediaQueries", "CSS.forcePseudoState",
               "CSS.startRuleUsageTracking", "CSS.takeCoverageDelta", "CSS.stopRuleUsageTracking"});
    // Its edits are of one document's sheets, which the first names.
    h.on("CSS.setStyleTexts", [](Host& h, const CallPtr& c) {
        const std::vector<JsonValue>& edits = c->param("edits").array;
        const std::string id = edits.empty() ? std::string() : edits.front().get("styleSheetId").string;
        const uint64_t comp = std::strtoull(id.c_str(), nullptr, 10);
        if (id.find('.') == std::string::npos || !h.hasAgent(comp))
            return h.fail(c, kServerError, "No style sheet with given id found");
        h.toAgent(comp, c);
    });
    for (const char* name : {"Accessibility.getFullAXTree", "Accessibility.getRootAXNode",
                             "Accessibility.getPartialAXTree", "Accessibility.getChildAXNodes",
                             "Accessibility.getAXNodeAndAncestors", "Accessibility.queryAXTree"}) {
        h.on(name, [](Host& h, const CallPtr& c) {
            if (h.windowOf(c)) return h.fail(c, kServerError, "bro keeps an accessibility tree of the app's own window only");
            uint64_t comp = 0;
            std::string why;
            if (!h.compartmentOf(c, comp, why)) return h.fail(c, kServerError, why);
            h.toAgent(comp, c);
        });
    }
}

}  // namespace bro::cdp
