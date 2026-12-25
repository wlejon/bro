// CSS style proxy, computedStyle, and CSS custom property handling.

#include "bronze_host/bronze_host.h"
#include "bronze_host/host_builder.h"
#include "bronze_host/host_class.h"
#include "bronze_host/host_custom_elements.h"
#include "bronze_host/host_runtime.h"
#include "bronze_host/host_node.h"
#include "bronze_host/host_element.h"
#include "bronze_host/host_proxy.h"
#include "bronze_host/host_node_sweep.h"
#include "bronze_host/host_list_iteration.h"

#include "dom/document.h"
#include "dom/element.h"
#include "dom/pseudo_id.h"
#include "dom/style_proxy.h"
#include "engine/engine.h"
#include "engine/view_transitions.h"
#include "layout/computed_style.h"
#include "css/properties.h"
#include "css/selector_parser.h"
#include "bronze_host/host_values.h"
#include "util/asset_path.h"
#include "util/log.h"
#include "util/remote_asset.h"
#include "bronze_host/host_events.h"

#include <algorithm>
#include <cctype>
#include <functional>
#include <set>
#include <string>
#include <unordered_set>
#include <vector>

namespace bro::bronze_host {

namespace {

// ---------------------------------------------------------------------------
// style
// ---------------------------------------------------------------------------
// The name an app wrote, in the spelling StyleProxy stores. Both are legal JS
// — `style.backgroundColor` and `style['background-color']` name one property
// on the web — and a custom property (`--brand`) is neither, so it passes
// through untouched: kebab-casing it would turn `--fooBar` into `--foo-bar`.
std::string styleKeyToCss(const std::string& key) {
    if (key.size() >= 2 && key[0] == '-' && key[1] == '-') return key;
    if (key == "cssFloat") return "float";
    if (key.starts_with("webkit") && key.size() > 6 && std::isupper(static_cast<unsigned char>(key[6])))
        return "-" + dom::StyleProxy::camelToKebab(key);
    return dom::StyleProxy::camelToKebab(key);
}

// Whether `css` (a dashed name, as styleKeyToCss gives it) is a property the
// engine supports: every such name is a member of every CSSStyleDeclaration on
// the web, set or not, which is what feature detection asks (`'transform' in
// el.style`, Leaflet's and jQuery's vendor-prefix probes: a `false` there made
// Leaflet write every position to style['false']). `webkitX` / `WebkitX` are
// the -webkit- aliases Blink keeps; Moz, ms and O prefixes are not members.
bool supportedCssProperty(std::string css) {
    static const std::unordered_set<std::string> known = [] {
        std::unordered_set<std::string> s;
        for (const auto& def : htmlayout::css::knownProperties()) s.insert(def.name);
        return s;
    }();
    if (css.size() > 2 && css[0] == '-' && css[1] == '-') return false;  // custom: only when set
    if (css == "css-float") css = "float";
    if (css.rfind("webkit-", 0) == 0) css = "-" + css;
    if (css.rfind("-webkit-", 0) == 0 && !known.count(css)) css.erase(0, 8);
    return known.count(css) > 0 || htmlayout::css::isShorthandProperty(css);
}

}  // namespace

// CSSStyleDeclaration.prototype (js/cssom_style.js), which element.style and the
// computed style are born on: `instanceof CSSStyleDeclaration`, its toString
// tag and constructor. Their members are the objects' own, answered first.
static Value styleDeclarationProto() {
    ev::GlobalValue hooks = ev::globalValue("__bro_cssom");
    if (!hooks.found || !ev::isObject(hooks.value)) return ev::undefined();
    Value proto = ev::getProperty(hooks.value, "declarationProto");
    return ev::isObject(proto) ? proto : ev::undefined();
}

constexpr uint32_t kHostProxyStyleDecl = 0x5354594Cu;

struct StyleDeclState {
    StateRef st;
    bool computed = false;
    std::string pseudoText;        // what `pseudo` points to
    const char* pseudo = nullptr;  // that pseudo-element's computed style ("before", "highlight:name")
    bool noSuchPseudo = false;
    dom::PseudoId transition = dom::PseudoId::None;  // a ::view-transition pseudo-element's
    StyleDeclState(HostNodeState* raw, bool isComputed) : st(raw), computed(isComputed) {}
};

StyleDeclState* styleDeclStateOf(Value self) {
    return static_cast<StyleDeclState*>(hostProxyState(self, kHostProxyStyleDecl));
}

bool styleIndexKey(const std::string& key, size_t& out) {
    if (key.empty() || key.size() > 9) return false;
    for (char c : key)
        if (!std::isdigit(static_cast<unsigned char>(c))) return false;
    if (key.size() > 1 && key[0] == '0') return false;
    out = static_cast<size_t>(std::stoul(key));
    return true;
}

void stripConstructorAndProto(Value obj) {
    ev::Persistent o(obj);
    ev::GlobalValue refl = ev::globalValue("Reflect");
    if (refl.found && ev::isObject(refl.value)) {
        ev::Persistent r(refl.value);
        ev::Persistent del(ev::getProperty(r.get(), "deleteProperty"));
        if (ev::isFunction(del.get())) {
            ev::Persistent key(ev::fromUtf8("constructor"));
            const Value args[2] = {o.get(), key.get()};
            ev::call(del.get(), ev::undefined(), std::span<const Value>(args, 2));
        }
    }
    ev::setPrototype(o.get(), ev::null());
}

HostClass g_elementStyleMethodsClass;
HostClass g_computedStyleMethodsClass;

// What that prototype's own accessors would read from the instance:
// answered here so they never reach it.
void installCommonDeclarationSurface(ObjectBuilder& b) {
    b.accessor("parentRule", [](Value, std::span<const Value>) { return ev::null(); }, nullptr);
    installArrayLikeIteration(b.get(), /*withForEach=*/true);
}

// A property of the element's own style as script reads it, its priority apart.
static std::string inlineValue(dom::Element* el, const std::string& name, bool* important = nullptr) {
    std::string value = el->style().getProperty(name);
    const bool was = dom::StyleProxy::splitImportant(value);
    if (important) *important = was;
    return value;
}

// Sets one, or takes it away for a blank value. A priority is no part of a
// value: one with it in is not set.
static void setInlineValue(dom::Element* el, const std::string& name, const std::string& value, bool important) {
    if (std::all_of(value.begin(), value.end(), [](unsigned char c) { return std::isspace(c) != 0; })) {
        el->style().removeProperty(name);
        return;
    }
    std::string bare = value;
    if (dom::StyleProxy::splitImportant(bare)) return;
    el->style().setProperty(name, important ? value + " !important" : value);
}

void decorateElementStyleMethods(ObjectBuilder& b) {
    b.def("setProperty", 2, [](Value self, std::span<const Value> a) -> Value {
        StyleDeclState* s = styleDeclStateOf(self);
        if (!s) return ev::throwTypeError("Illegal invocation");
        Value nameV = argAt(a, 0), valV = argAt(a, 1);
        if (!s->st->el || ev::isObject(nameV) || ev::isUndefined(nameV)) return ev::undefined();
        std::string name = ev::toUtf8(nameV);
        std::string val = (!ev::isObject(valV) && !ev::isUndefined(valV)) ? ev::toUtf8(valV) : "";
        Value priorityV = argAt(a, 2);
        std::string priority = ev::isUndefined(priorityV) || ev::isNull(priorityV) || ev::isObject(priorityV)
                                   ? std::string() : ev::toUtf8(priorityV);
        for (char& c : priority) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        if (!priority.empty() && priority != "important") return ev::undefined();
        setInlineValue(s->st->el, name, val, !priority.empty());
        runCustomElementReactions();
        return ev::undefined();
    });
    b.def("getPropertyValue", 1, [](Value self, std::span<const Value> a) -> Value {
        StyleDeclState* s = styleDeclStateOf(self);
        if (!s) return ev::throwTypeError("Illegal invocation");
        Value nameV = argAt(a, 0);
        if (!s->st->el || ev::isObject(nameV) || ev::isUndefined(nameV)) return ev::fromUtf8("");
        return ev::fromUtf8(inlineValue(s->st->el, ev::toUtf8(nameV)));
    });
    b.def("getPropertyPriority", 1, [](Value self, std::span<const Value> a) -> Value {
        StyleDeclState* s = styleDeclStateOf(self);
        if (!s) return ev::throwTypeError("Illegal invocation");
        Value nameV = argAt(a, 0);
        if (!s->st->el || ev::isObject(nameV) || ev::isUndefined(nameV)) return ev::fromUtf8("");
        bool important = false;
        inlineValue(s->st->el, ev::toUtf8(nameV), &important);
        return ev::fromUtf8(important ? "important" : "");
    });
    b.def("removeProperty", 1, [](Value self, std::span<const Value> a) -> Value {
        StyleDeclState* s = styleDeclStateOf(self);
        if (!s) return ev::throwTypeError("Illegal invocation");
        Value nameV = argAt(a, 0);
        if (!s->st->el || ev::isObject(nameV) || ev::isUndefined(nameV)) return ev::fromUtf8("");
        std::string name = ev::toUtf8(nameV);
        std::string old = inlineValue(s->st->el, name);
        s->st->el->style().removeProperty(name);
        runCustomElementReactions();
        return ev::fromUtf8(old);
    });
    b.def("item", 1, [](Value self, std::span<const Value> a) -> Value {
        StyleDeclState* s = styleDeclStateOf(self);
        if (!s) return ev::throwTypeError("Illegal invocation");
        if (!s->st->el || a.empty()) return ev::fromUtf8("");
        size_t idx = satCast<size_t>(ev::toDouble(a[0]));
        const auto& props = s->st->el->style().properties();
        if (idx >= props.size()) return ev::fromUtf8("");
        auto it = props.begin();
        std::advance(it, idx);
        return ev::fromUtf8(it->first);
    });
    b.accessor("length",
               [](Value self, std::span<const Value>) -> Value {
                   StyleDeclState* s = styleDeclStateOf(self);
                   if (!s) return ev::throwTypeError("Illegal invocation");
                   if (!s->st->el) return ev::fromDouble(0.0);
                   return ev::fromDouble(static_cast<double>(s->st->el->style().size()));
               },
               nullptr);
    b.accessor("cssText",
               [](Value self, std::span<const Value>) -> Value {
                   StyleDeclState* s = styleDeclStateOf(self);
                   if (!s) return ev::throwTypeError("Illegal invocation");
                   if (!s->st->el) return ev::fromUtf8("");
                   return ev::fromUtf8(s->st->el->style().cssText());
               },
               [](Value self, std::span<const Value> a) -> Value {
                   StyleDeclState* s = styleDeclStateOf(self);
                   if (!s) return ev::throwTypeError("Illegal invocation");
                   Value v = argAt(a, 0);
                   if (!s->st->el || ev::isObject(v)) return ev::undefined();
                   s->st->el->style().setCssText(ev::isUndefined(v) ? "" : ev::toUtf8(v));
                   runCustomElementReactions();
                   return ev::undefined();
               });
    installCommonDeclarationSurface(b);
    stripConstructorAndProto(b.get());
}

Value elementStyleMethods() {
    if (!g_elementStyleMethodsClass.installed()) {
        g_elementStyleMethodsClass.install("__BroElementStyleMethods", 0, nullptr,
                                           decorateElementStyleMethods, /*global=*/false);
    }
    return g_elementStyleMethodsClass.prototype();
}

Value makeStyleObject(HostNodeState* raw) {
    auto sd = std::make_shared<StyleDeclState>(raw, false);
    HostProxyTraps t;
    t.methods = elementStyleMethods();
    t.proto = styleDeclarationProto();
    t.kindTag = kHostProxyStyleDecl;
    t.state = sd;
    t.get = [sd](const std::string& key, Value& out) {
        if (!sd->st->el) return false;
        size_t idx = 0;
        if (styleIndexKey(key, idx)) {
            const auto& props = sd->st->el->style().properties();
            if (idx < props.size()) {
                auto it = props.begin();
                std::advance(it, idx);
                out = ev::fromUtf8(it->first);
                return true;
            }
            out = ev::undefined();
            return true;
        }
        out = ev::fromUtf8(inlineValue(sd->st->el, styleKeyToCss(key)));
        return true;
    };
    t.set = [sd](const std::string& key, Value v) {
        if (!sd->st->el || ev::isObject(v)) return;
        if (key == "cssText") {
            sd->st->el->style().setCssText(ev::isUndefined(v) || ev::isNull(v) ? "" : ev::toUtf8(v));
            runCustomElementReactions();
            return;
        }
        const std::string css = styleKeyToCss(key);
        if (ev::isUndefined(v) || ev::isNull(v)) {
            sd->st->el->style().removeProperty(css);
        } else {
            setInlineValue(sd->st->el, css, ev::toUtf8(v), /*important=*/false);
        }
        runCustomElementReactions();
    };
    t.has = [sd](const std::string& key) {
        if (!sd->st->el) return false;
        size_t idx = 0;
        if (styleIndexKey(key, idx)) return idx < sd->st->el->style().size();
        const std::string css = styleKeyToCss(key);
        return supportedCssProperty(css) || !sd->st->el->style().getProperty(css).empty();
    };
    t.ownKeys = [sd]() {
        std::vector<std::string> keys;
        if (!sd->st->el) return keys;
        for (const auto& [name, value] : sd->st->el->style().properties()) {
            (void)value;
            keys.push_back(name);
        }
        return keys;
    };
    t.remove = [sd](const std::string& key) {
        if (sd->st->el) sd->st->el->style().removeProperty(styleKeyToCss(key));
    };
    return makeHostProxy(std::move(t));
}

// What getComputedStyle() answers: the RESOLVED value of each property — used
// widths off the layout box, lengths absolutised to px, colours serialised to
// rgb() — rather than whatever string the author wrote. The resolution itself
// is layout::computedProperty, shared with bro's own JS bindings, because two
// binding layers over one engine must not disagree about what an element's
// computed width is.
//
// Read-only: writing a property, or cssText, throws NoModificationAllowedError.
//
// Layout is flushed on every read rather than once when the object is built.
// The object is LIVE — the web hands back a declaration that keeps tracking the
// element — so a UI that reads a width, changes a class and reads again must
// see the second answer, and a snapshot taken at construction would hand back
// the first.
// A computed url() is an absolute URL, quoted, as a browser serialises it:
// url("bro://app/css/img/a.png") for `url(img/a.png)` in css/s.css, which
// the cascade has already rebased onto the sheet's file. Leaflet finds its
// marker images by reading this off a probe element.
static std::string absoluteCssUrls(const std::string& value, dom::Document* doc) {
    if (value.find("url(") == std::string::npos) return value;
    std::string out;
    size_t i = 0;
    while (i < value.size()) {
        size_t at = value.find("url(", i);
        if (at == std::string::npos) { out.append(value, i, std::string::npos); break; }
        size_t close = value.find(')', at + 4);
        if (close == std::string::npos) { out.append(value, i, std::string::npos); break; }
        out.append(value, i, at - i);
        std::string body = value.substr(at + 4, close - at - 4);
        if (body.size() >= 2 && (body.front() == '"' || body.front() == '\'') && body.back() == body.front())
            body = body.substr(1, body.size() - 2);
        std::string unescaped;
        for (size_t k = 0; k < body.size(); ++k) {
            if (body[k] == '\\' && k + 1 < body.size()) ++k;
            unescaped += body[k];
        }
        std::string url;
        if (unescaped.rfind("data:", 0) == 0) {
            url = unescaped;
        } else if ((!unescaped.empty() && unescaped[0] == '/' && unescaped.rfind("//", 0) != 0) ||
                   util::isDrivePath(unescaped)) {
            url = hostEngine() ? hostEngine()->appUrlForPath(unescaped) : std::string();
            if (url.empty()) {
                std::string path = unescaped;
                std::replace(path.begin(), path.end(), '\\', '/');
                url = (util::isDrivePath(path) ? "file:///" : "file://") + path;
            }
        } else {
            url = util::resolveUrl(documentBaseUrl(doc), unescaped);
        }
        out += "url(\"";
        for (char ch : url) { if (ch == '"' || ch == '\\') out += '\\'; out += ch; }
        out += "\")";
        i = close + 1;
    }
    return out;
}

// A declaration with nothing in it: of an element that is in no document, or of
// a pseudo-element that is none.
static bool computedIsEmpty(const StyleDeclState* s) {
    return !s || !s->st->el || s->noSuchPseudo || !hostIsConnected(s->st->el);
}

// It lists every longhand, then these: the custom properties the element
// declares or inherits.
static std::vector<std::string> computedCustomNames(const StyleDeclState* s) {
    if (computedIsEmpty(s)) return {};
    hostEngine()->flushLayoutForRead(s->st->el->document());
    const auto& style = s->pseudo && s->st->el->hasPseudo(s->pseudo) ? s->st->el->pseudoStyle(s->pseudo)
                                                                       : s->st->el->computedStyle();
    std::set<std::string> custom;
    for (const auto& [name, value] : style)
        if (htmlayout::css::ComputedStyle::isCustom(name)) custom.insert(name);
    if (style.inheritedVars)
        for (const auto& [name, value] : *style.inheritedVars) custom.insert(name);
    return {custom.begin(), custom.end()};
}

static size_t computedNameCount(const StyleDeclState* s) {
    return computedIsEmpty(s) ? 0 : layout::computedLonghands().size() + computedCustomNames(s).size();
}

// The name at `i`, empty past the last.
static std::string computedNameAt(const StyleDeclState* s, size_t i) {
    if (computedIsEmpty(s)) return {};
    const std::vector<std::string>& longhands = layout::computedLonghands();
    if (i < longhands.size()) return longhands[i];
    const std::vector<std::string> custom = computedCustomNames(s);
    i -= longhands.size();
    return i < custom.size() ? custom[i] : std::string();
}

static Value throwComputedReadOnly() {
    return ev::throwValue(hostMakeDomError("NoModificationAllowedError", "A computed style is read-only."));
}

std::string resolveComputedCss(StyleDeclState* s, const std::string& css) {
    if (computedIsEmpty(s)) return std::string();
    if (s->transition != dom::PseudoId::None) {
        engine::ViewTransitions* vt = hostEngine()->existingViewTransitions();
        if (!vt || !vt->active() || s->st->el != hostEngine()->document()->documentElement()) return std::string();
        hostEngine()->flushLayoutForRead(s->st->el->document());
        const htmlayout::css::ComputedStyle* style = vt->styleOf(s->transition);
        if (!style) return std::string();
        const auto it = style->find(css);
        return it != style->end() ? it->second : htmlayout::css::initialValue(css);
    }
    hostEngine()->flushLayoutForRead(s->st->el->document());
    return absoluteCssUrls(layout::computedProperty(s->st->el, css, hostEngine()->textMetrics(), s->pseudo),
                           s->st->el->document());
}

void decorateComputedStyleMethods(ObjectBuilder& b) {
    b.def("getPropertyValue", 1, [](Value self, std::span<const Value> a) -> Value {
        StyleDeclState* s = styleDeclStateOf(self);
        if (!s) return ev::throwTypeError("Illegal invocation");
        Value nameV = argAt(a, 0);
        if (ev::isObject(nameV) || ev::isUndefined(nameV)) return ev::fromUtf8("");
        std::string name = ev::toUtf8(nameV);
        // Property names ignore case, custom ones do not.
        if (!name.starts_with("--"))
            for (char& c : name) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        return ev::fromUtf8(resolveComputedCss(s, name));
    });
    b.def("getPropertyPriority", 1, [](Value, std::span<const Value>) { return ev::fromUtf8(""); });
    b.def("item", 1, [](Value self, std::span<const Value> a) -> Value {
        StyleDeclState* s = styleDeclStateOf(self);
        if (!s) return ev::throwTypeError("Illegal invocation");
        return ev::fromUtf8(computedNameAt(s, satCast<uint32_t>(ev::toDouble(argAt(a, 0)))));
    });
    b.accessor("length",
               [](Value self, std::span<const Value>) -> Value {
                   StyleDeclState* s = styleDeclStateOf(self);
                   if (!s) return ev::throwTypeError("Illegal invocation");
                   return ev::fromDouble(static_cast<double>(computedNameCount(s)));
               },
               nullptr);
    b.accessor("cssText", [](Value, std::span<const Value>) { return ev::fromUtf8(""); }, nullptr);
    b.def("setProperty", 2, [](Value, std::span<const Value>) -> Value { return throwComputedReadOnly(); });
    b.def("removeProperty", 1, [](Value, std::span<const Value>) -> Value { return throwComputedReadOnly(); });
    installCommonDeclarationSurface(b);
    stripConstructorAndProto(b.get());
}

Value computedStyleMethods() {
    if (!g_computedStyleMethodsClass.installed()) {
        g_computedStyleMethodsClass.install("__BroComputedStyleMethods", 0, nullptr,
                                            decorateComputedStyleMethods, /*global=*/false);
    }
    return g_computedStyleMethodsClass.prototype();
}

Value makeComputedStyleObject(HostNodeState* raw, const char* pseudo, dom::PseudoId transition) {
    auto sd = std::make_shared<StyleDeclState>(raw, true);
    if (pseudo) {
        sd->pseudoText = pseudo;
        if (*pseudo) sd->pseudo = sd->pseudoText.c_str();
        else sd->noSuchPseudo = true;
    }
    sd->transition = transition;
    HostProxyTraps t;
    t.methods = computedStyleMethods();
    t.proto = styleDeclarationProto();
    t.kindTag = kHostProxyStyleDecl;
    t.state = sd;
    t.get = [sd](const std::string& key, Value& out) {
        size_t idx = 0;
        if (styleIndexKey(key, idx)) {
            const std::string name = computedNameAt(sd.get(), idx);
            if (!name.empty()) out = ev::fromUtf8(name);
            return true;
        }
        out = ev::fromUtf8(resolveComputedCss(sd.get(), styleKeyToCss(key)));
        return true;
    };
    t.set = [](const std::string& key, Value) {
        if (key == "cssText" || supportedCssProperty(styleKeyToCss(key))) throwComputedReadOnly();
    };
    t.has = [sd](const std::string& key) {
        size_t idx = 0;
        if (styleIndexKey(key, idx)) return idx < computedNameCount(sd.get());
        const std::string css = styleKeyToCss(key);
        return supportedCssProperty(css) || !resolveComputedCss(sd.get(), css).empty();
    };
    t.ownKeys = [sd]() {
        std::vector<std::string> names;
        if (computedIsEmpty(sd.get())) return names;
        names = layout::computedLonghands();
        const std::vector<std::string> custom = computedCustomNames(sd.get());
        names.insert(names.end(), custom.begin(), custom.end());
        return names;
    };
    return makeHostProxy(std::move(t));
}

// The pseudo-element a getComputedStyle() argument names, as the cascade calls
// it ("before", "highlight:name", "view-transition-old(card)"); empty for text
// that is not one pseudo-element and no more.
static std::string pseudoElementNamed(const std::string& text) {
    namespace css = htmlayout::css;
    std::string prepared;
    if (!css::prepareSelectorText(text, prepared) || prepared.empty() ||
        std::isspace(static_cast<unsigned char>(prepared.back())))
        return {};
    const css::ParsedSelector parsed = css::parseComplexSelector(prepared, css::SelectorContext{});
    if (parsed.chain.entries.size() != 1) return {};
    const auto& simples = parsed.chain.entries[0].compound.simples;
    if (simples.size() != 1 || simples[0].type != css::SimpleSelectorType::PseudoElement) return {};
    const css::SimpleSelector& s = simples[0];
    if (s.value == "part" || s.value == "slotted" || s.value.starts_with("cue")) return {};
    if (s.value.starts_with("-webkit-") && !s.value.starts_with("-webkit-scrollbar")) return {};
    if (s.identArgs.empty()) return s.value;
    // One name: `*` and classes select, they do not name.
    if (s.identArgs.size() != 1 || s.identArgs[0] == "*") return {};
    return s.value + "(" + s.identArgs[0] + ")";
}

Value hostComputedStyleFor(Value elValue, Value pseudo) {
    HostNodeState* st = nullptr;
    if (ev::isObject(elValue)) {
        auto* candidate = hostNodeStateOfValue(elValue);
        if (candidate && candidate->el) st = candidate;
    }
    hostSweepTouch(st);
    if (!st) {
        // getComputedStyle(somethingElse). The web throws; bro's own bindings
        // answer an object whose every property is the empty string, and the
        // two surfaces over one engine agree rather than one of them being
        // stricter. A UI probing an optional element gets "" either way.
        ObjectBuilder empty;
        empty.def("getPropertyValue", 1, [](Value, std::span<const Value>) {
            return ev::fromUtf8("");
        });
        return empty.get();
    }
    // What does not start with a colon names no pseudo-element: the element's.
    if (ev::isString(pseudo)) {
        const std::string text = ev::toUtf8(pseudo);
        if (text.starts_with(':')) {
            const std::string named = pseudoElementNamed(text);
            const dom::Document* doc = st->el->document();
            if (named.starts_with("view-transition") && doc && st->el == doc->documentElement())
                if (const dom::PseudoId t = dom::viewTransitionPseudo("::" + named); t != dom::PseudoId::None)
                    return makeComputedStyleObject(st, nullptr, t);
            return makeComputedStyleObject(st, named.c_str());
        }
    }
    return makeComputedStyleObject(st);
}

void decorateElementStyle(ObjectBuilder& b) {
    // ---- style / classList, both built on first read ----------------------
    b.accessor("style",
               [](Value self_, std::span<const Value>) {
                   HostNodeState* st = hostNodeStateOfValue(self_);
                   if (!st) return ev::undefined();
                   if (!st->hasStyle && st->el) {
                       Value s = makeStyleObject(st);
                       st->styleObj.set(s);
                       st->hasStyle = true;
                   }
                   return st->styleObj.get();
               },
               // Assigned to, it is its cssText that is set.
               [](Value self_, std::span<const Value> a) {
                   HostNodeState* st = hostNodeStateOfValue(self_);
                   const Value v = argAt(a, 0);
                   if (st && st->el && !ev::isObject(v))
                       st->el->style().setCssText(ev::isUndefined(v) ? "" : ev::toUtf8(v));
                   runCustomElementReactions();
                   return ev::undefined();
               });
}

}  // namespace bro::bronze_host
