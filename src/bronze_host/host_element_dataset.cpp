// dataset, and DOMTokenList: classList and the reflected token sets (relList,
// sandbox, sizes, blocking, output.htmlFor).

#include "bronze_host/host_list_iteration.h"
#include "bronze_host/host_list_proxy.h"
#include "bronze_host/bronze_host.h"
#include "bronze_host/host_builder.h"
#include "bronze_host/host_node.h"
#include "bronze_host/host_element.h"
#include "bronze_host/host_proxy.h"
#include "bronze_host/host_node_sweep.h"
#include "bronze_host/host_dom_lists.h"
#include "bronze_host/host_reflect.h"
#include "bronze_host/host_values.h"

#include "dom/element.h"

#include <algorithm>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace bro::bronze_host {

namespace {

// HTML's ASCII whitespace: not a vertical tab, which isspace() takes for one.
bool isAsciiSpace(char c) { return c == ' ' || c == '\t' || c == '\n' || c == '\f' || c == '\r'; }
bool isAsciiUpper(char c) { return c >= 'A' && c <= 'Z'; }
bool isAsciiLower(char c) { return c >= 'a' && c <= 'z'; }

std::string asciiLower(std::string s) {
    for (char& c : s)
        if (isAsciiUpper(c)) c = static_cast<char>(c - 'A' + 'a');
    return s;
}

// ---------------------------------------------------------------------------
// Token sets
// ---------------------------------------------------------------------------
std::vector<std::string> tokensOf(dom::Element* el, const std::string& attr) {
    std::vector<std::string> out;
    if (!el) return out;
    const std::string s = el->getAttribute(attr);
    size_t i = 0;
    while (i < s.size()) {
        while (i < s.size() && isAsciiSpace(s[i])) ++i;
        size_t start = i;
        while (i < s.size() && !isAsciiSpace(s[i])) ++i;
        if (i > start) {
            std::string tok = s.substr(start, i - start);
            // The token set is ordered and duplicate-free (DOM §7.1).
            if (std::find(out.begin(), out.end(), tok) == out.end()) out.push_back(std::move(tok));
        }
    }
    return out;
}

// DOM's "update steps": an empty set leaves an absent attribute absent.
void writeTokens(dom::Element* el, const std::string& attr, const std::vector<std::string>& list) {
    if (list.empty() && !el->hasAttribute(attr)) return;
    std::string s;
    for (const std::string& c : list) {
        if (!s.empty()) s += ' ';
        s += c;
    }
    writeReflected(el, attr, s);
}

bool hasToken(dom::Element* el, const std::string& attr, const std::string& name) {
    for (const std::string& c : tokensOf(el, attr))
        if (c == name) return true;
    return false;
}

// "" is a SyntaxError and whitespace an InvalidCharacterError (DOM §7.1
// "validate a token"), the first for any of the tokens before the second.
void validateTokens(const std::vector<std::string>& names) {
    for (const std::string& name : names)
        if (name.empty())
            ev::throwValue(hostMakeDomError("SyntaxError", "The token provided must not be empty."));
    for (const std::string& name : names)
        if (std::any_of(name.begin(), name.end(), isAsciiSpace))
            ev::throwValue(hostMakeDomError("InvalidCharacterError",
                                            "The token provided ('" + name +
                                                "') contains HTML space characters, which are not valid in tokens."));
}

std::vector<std::string> tokenArguments(std::span<const Value> a) {
    std::vector<std::string> names;
    for (const Value& v : a) names.push_back(hostDomString(v));
    return names;
}

// The tokens an attribute defines (DOM's "supported tokens"), and whether it
// defines any.
bool supportedTokens(const dom::Element* el, const std::string& attr, std::span<const std::string_view>& out) {
    static constexpr std::string_view kLink[] = {
        "stylesheet", "icon", "alternate", "preload", "modulepreload", "prefetch", "preconnect", "dns-prefetch",
        "prerender", "next", "manifest", "apple-touch-icon", "apple-touch-icon-precomposed", "canonical"};
    static constexpr std::string_view kHyperlink[] = {"noreferrer", "noopener", "opener"};
    static constexpr std::string_view kSandbox[] = {
        "allow-downloads", "allow-forms", "allow-modals", "allow-orientation-lock", "allow-pointer-lock",
        "allow-popups", "allow-popups-to-escape-sandbox", "allow-presentation", "allow-same-origin", "allow-scripts",
        "allow-top-navigation", "allow-top-navigation-by-user-activation", "allow-top-navigation-to-custom-protocols"};
    static constexpr std::string_view kBlocking[] = {"render"};
    static constexpr std::string_view kControls[] = {"nodownload", "nofullscreen", "noplaybackrate", "noremoteplayback"};
    if (attr == "rel") out = asciiLower(el->tagName()) == "link" ? std::span<const std::string_view>(kLink) : kHyperlink;
    else if (attr == "sandbox") out = kSandbox;
    else if (attr == "blocking") out = kBlocking;
    else if (attr == "controlslist") out = kControls;
    else return false;
    return true;
}

// ---------------------------------------------------------------------------
// dataset (HTML §3.2.6.6): `data-user-id` <-> `dataset.userId`
// ---------------------------------------------------------------------------

// False for a name no attribute can answer to: `foo-bar`, a hyphen before a
// lower-case letter.
bool datasetKeyToAttr(const std::string& key, std::string& out) {
    out = "data-";
    for (size_t i = 0; i < key.size(); ++i) {
        if (key[i] == '-' && i + 1 < key.size() && isAsciiLower(key[i + 1])) return false;
        if (isAsciiUpper(key[i])) {
            out += '-';
            out += static_cast<char>(key[i] - 'A' + 'a');
        } else {
            out += key[i];
        }
    }
    return true;
}

bool datasetAttrToKey(const std::string& attr, std::string& out) {
    if (attr.compare(0, 5, "data-") != 0 || std::any_of(attr.begin(), attr.end(), isAsciiUpper)) return false;
    out.clear();
    for (size_t i = 5; i < attr.size(); ++i) {
        if (attr[i] == '-' && i + 1 < attr.size() && isAsciiLower(attr[i + 1])) {
            out += static_cast<char>(attr[++i] - 'a' + 'A');
        } else {
            out += attr[i];
        }
    }
    return true;
}

constexpr uint32_t kTokenListTag = 0x544F4B4Cu;  // 'TOKL'

struct TokenListState {
    StateRef st;
    std::string attr;
    TokenListState(HostNodeState* raw, std::string attrName)
        : st(raw), attr(std::move(attrName)) {}
};

TokenListState* tokenListStateOf(Value self) {
    return static_cast<TokenListState*>(listViewState(self, kTokenListTag));
}

}  // namespace

Value makeDatasetObject(HostNodeState* raw) {
    StateRef st(raw);
    HostProxyTraps t;
    t.proto = domStringMapProto();
    t.get = [st](const std::string& key, Value& out) {
        std::string attr;
        if (!st->el || !datasetKeyToAttr(key, attr) || !st->el->hasAttribute(attr)) return false;
        out = ev::fromUtf8(st->el->getAttribute(attr));
        return true;
    };
    t.set = [st](const std::string& key, Value v) {
        const std::string text = hostDomString(v);
        if (!st->el) return;
        std::string attr;
        if (!datasetKeyToAttr(key, attr))
            ev::throwValue(hostMakeDomError("SyntaxError", "'" + key + "' is not a valid property name."));
        if (std::any_of(attr.begin(), attr.end(), [](char c) {
                return isAsciiSpace(c) || c == '\0' || c == '/' || c == '=' || c == '>';
            }))
            ev::throwValue(hostMakeDomError("InvalidCharacterError", "'" + attr + "' is not a valid attribute name."));
        writeReflected(st->el, attr, text);
    };
    t.has = [st](const std::string& key) {
        std::string attr;
        return st->el && datasetKeyToAttr(key, attr) && st->el->hasAttribute(attr);
    };
    t.ownKeys = [st]() {
        std::vector<std::string> keys;
        if (!st->el) return keys;
        for (const auto& [name, value] : st->el->attributes()) {
            (void)value;
            std::string key;
            if (datasetAttrToKey(name, key)) keys.push_back(key);
        }
        return keys;
    };
    t.remove = [st](const std::string& key) {
        std::string attr;
        if (st->el && datasetKeyToAttr(key, attr)) removeReflected(st->el, attr);
    };
    return makeHostProxy(std::move(t));
}

void decorateDomTokenListProto(ObjectBuilder& b) {
    // (Arity 0: a call with no token has none, not `undefined`.)
    b.def("add", 0, [](Value self, std::span<const Value> a) -> Value {
        TokenListState* ts = tokenListStateOf(self);
        if (!ts) return ev::throwTypeError("Illegal invocation");
        const std::vector<std::string> names = tokenArguments(a);
        validateTokens(names);
        if (!ts->st->el) return ev::undefined();
        std::vector<std::string> list = tokensOf(ts->st->el, ts->attr);
        for (const std::string& name : names)
            if (std::find(list.begin(), list.end(), name) == list.end()) list.push_back(name);
        writeTokens(ts->st->el, ts->attr, list);
        return ev::undefined();
    });
    b.def("remove", 0, [](Value self, std::span<const Value> a) -> Value {
        TokenListState* ts = tokenListStateOf(self);
        if (!ts) return ev::throwTypeError("Illegal invocation");
        const std::vector<std::string> names = tokenArguments(a);
        validateTokens(names);
        if (!ts->st->el) return ev::undefined();
        std::vector<std::string> list = tokensOf(ts->st->el, ts->attr);
        for (const std::string& name : names) std::erase(list, name);
        writeTokens(ts->st->el, ts->attr, list);
        return ev::undefined();
    });
    b.def("contains", 1, [](Value self, std::span<const Value> a) -> Value {
        TokenListState* ts = tokenListStateOf(self);
        if (!ts) return ev::throwTypeError("Illegal invocation");
        const std::string name = hostDomString(argAt(a, 0));
        return ev::fromBool(ts->st->el && hasToken(ts->st->el, ts->attr, name));
    });
    b.def("toggle", 1, [](Value self, std::span<const Value> a) -> Value {
        TokenListState* ts = tokenListStateOf(self);
        if (!ts) return ev::throwTypeError("Illegal invocation");
        const std::string name = hostDomString(argAt(a, 0));
        validateTokens({name});
        if (!ts->st->el) return ev::fromBool(false);
        const bool present = hasToken(ts->st->el, ts->attr, name);
        const bool want = (a.size() > 1 && !ev::isUndefined(a[1])) ? ev::toBool(a[1]) : !present;
        if (want == present) return ev::fromBool(want);
        std::vector<std::string> list = tokensOf(ts->st->el, ts->attr);
        if (want) list.push_back(name);
        else std::erase(list, name);
        writeTokens(ts->st->el, ts->attr, list);
        return ev::fromBool(want);
    });
    b.def("replace", 2, [](Value self, std::span<const Value> a) -> Value {
        TokenListState* ts = tokenListStateOf(self);
        if (!ts) return ev::throwTypeError("Illegal invocation");
        const std::string oldName = hostDomString(argAt(a, 0));
        const std::string newName = hostDomString(argAt(a, 1));
        validateTokens({oldName, newName});
        if (!ts->st->el) return ev::fromBool(false);
        std::vector<std::string> list = tokensOf(ts->st->el, ts->attr);
        auto it = std::find(list.begin(), list.end(), oldName);
        if (it == list.end()) return ev::fromBool(false);
        // An ordered set's "replace": the new token takes the first place
        // either of the two had.
        auto other = std::find(list.begin(), list.end(), newName);
        if (other == list.end() || other == it) {
            *it = newName;
        } else {
            *std::min(it, other) = newName;
            list.erase(std::max(it, other));
        }
        writeTokens(ts->st->el, ts->attr, list);
        return ev::fromBool(true);
    });
    b.def("supports", 1, [](Value self, std::span<const Value> a) -> Value {
        TokenListState* ts = tokenListStateOf(self);
        if (!ts) return ev::throwTypeError("Illegal invocation");
        const std::string name = asciiLower(hostDomString(argAt(a, 0)));
        std::span<const std::string_view> known;
        if (!ts->st->el || !supportedTokens(ts->st->el, ts->attr, known))
            return ev::throwTypeError("DOMTokenList has no supported tokens.");
        return ev::fromBool(std::find(known.begin(), known.end(), std::string_view(name)) != known.end());
    });
    b.def("item", 1, [](Value self, std::span<const Value> a) -> Value {
        TokenListState* ts = tokenListStateOf(self);
        if (!ts) return ev::throwTypeError("Illegal invocation");
        const uint32_t idx = u32At(a, 0);
        std::vector<std::string> list = tokensOf(ts->st->el, ts->attr);
        return idx < list.size() ? ev::fromUtf8(list[idx]) : ev::null();
    });
    b.accessor("length",
               [](Value self, std::span<const Value>) -> Value {
                   TokenListState* ts = tokenListStateOf(self);
                   if (!ts) return ev::throwTypeError("Illegal invocation");
                   return ev::fromDouble(static_cast<double>(tokensOf(ts->st->el, ts->attr).size()));
               },
               nullptr);
    b.accessor("value",
               [](Value self, std::span<const Value>) -> Value {
                   TokenListState* ts = tokenListStateOf(self);
                   if (!ts) return ev::throwTypeError("Illegal invocation");
                   return ev::fromUtf8(ts->st->el ? ts->st->el->getAttribute(ts->attr) : std::string());
               },
               [](Value self, std::span<const Value> a) -> Value {
                   TokenListState* ts = tokenListStateOf(self);
                   if (!ts) return ev::throwTypeError("Illegal invocation");
                   const std::string text = hostDomString(argAt(a, 0));
                   if (ts->st->el) writeReflected(ts->st->el, ts->attr, text);
                   return ev::undefined();
               });
    b.def("toString", 0, [](Value self, std::span<const Value>) -> Value {
        TokenListState* ts = tokenListStateOf(self);
        if (!ts) return ev::throwTypeError("Illegal invocation");
        return ev::fromUtf8(ts->st->el ? ts->st->el->getAttribute(ts->attr) : std::string());
    });
    installArrayLikeIteration(b.get(), /*withForEach=*/true);
}

Value makeTokenListObject(HostNodeState* raw, const std::string& attr) {
    auto ts = std::make_shared<TokenListState>(raw, attr);
    ListView view;
    view.proto = domTokenListProto();
    view.kindTag = kTokenListTag;
    view.state = ts;
    view.length = [ts]() { return static_cast<uint32_t>(tokensOf(ts->st->el, ts->attr).size()); };
    view.item = [ts](uint32_t i, Value& out) {
        const std::vector<std::string> list = tokensOf(ts->st->el, ts->attr);
        if (i >= list.size()) return false;
        out = ev::fromUtf8(list[i]);
        return true;
    };
    return makeListProxy(std::move(view));
}

Value reflectedTokenList(HostNodeState* st, const char* attr) {
    return hostCachedMember(st, attr, [&] { return makeTokenListObject(st, attr); });
}

void decorateElementDataset(ObjectBuilder& b) {
    b.accessor("classList",
               [](Value self_, std::span<const Value>) {
                   HostNodeState* st = hostNodeStateOfValue(self_);
                   if (!st) return ev::undefined();
                   if (!st->hasClassList && st->el) {
                       Value c = makeTokenListObject(st, "class");
                       st->classListObj.set(c);
                       st->hasClassList = true;
                   }
                   return st->classListObj.get();
               },
               [](Value self_, std::span<const Value> a) {
                   const std::string names = hostDomString(argAt(a, 0));
                   HostNodeState* st = hostNodeStateOfValue(self_);
                   if (st && st->el) writeReflected(st->el, "class", names);
                   return ev::undefined();
               });
    b.accessor("dataset",
               [](Value self_, std::span<const Value>) {
                   HostNodeState* st = hostNodeStateOfValue(self_);
                   if (!st) return ev::undefined();
                   // HTML, SVG and MathML elements have one; an Element of
                   // any other namespace does not.
                   if (st->el && st->el->ns() != dom::Element::Namespace::HTML &&
                       st->el->ns() != dom::Element::Namespace::SVG &&
                       st->el->ns() != dom::Element::Namespace::MathML)
                       return ev::undefined();
                   if (!st->hasDataset && st->el) {
                       Value d = makeDatasetObject(st);
                       st->datasetObj.set(d);
                       st->hasDataset = true;
                   }
                   return st->datasetObj.get();
               },
               nullptr);
}

}  // namespace bro::bronze_host
