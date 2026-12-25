// dataset proxy and classList / DOMTokenList handling.

#include "bronze_host/host_list_iteration.h"
#include "bronze_host/bronze_host.h"
#include "bronze_host/host_builder.h"
#include "bronze_host/host_node.h"
#include "bronze_host/host_element.h"
#include "bronze_host/host_proxy.h"
#include "bronze_host/host_node_sweep.h"
#include "bronze_host/host_dom_lists.h"
#include "bronze_host/host_values.h"

#include "dom/element.h"
#include "dom/style_proxy.h"

#include <algorithm>
#include <cctype>
#include <string>
#include <vector>

namespace bro::bronze_host {

namespace {

// ---------------------------------------------------------------------------
// classList
// ---------------------------------------------------------------------------
std::vector<std::string> tokensOf(dom::Element* el, const std::string& attr) {
    std::vector<std::string> out;
    if (!el) return out;
    const std::string s = el->getAttribute(attr);
    size_t i = 0;
    while (i < s.size()) {
        while (i < s.size() && std::isspace(static_cast<unsigned char>(s[i]))) ++i;
        size_t start = i;
        while (i < s.size() && !std::isspace(static_cast<unsigned char>(s[i]))) ++i;
        if (i > start) {
            std::string tok = s.substr(start, i - start);
            // The token set is ordered and duplicate-free (DOM §7.1).
            if (std::find(out.begin(), out.end(), tok) == out.end()) out.push_back(std::move(tok));
        }
    }
    return out;
}

void writeTokens(dom::Element* el, const std::string& attr, const std::vector<std::string>& list) {
    std::string s;
    for (const std::string& c : list) {
        if (!s.empty()) s += ' ';
        s += c;
    }
    el->setAttribute(attr, s);
}

bool hasToken(dom::Element* el, const std::string& attr, const std::string& name) {
    for (const std::string& c : tokensOf(el, attr))
        if (c == name) return true;
    return false;
}

// A token argument: "" is SyntaxError and whitespace InvalidCharacterError
// (DOM §7.1 "validate a token").
std::string validToken(Value v) {
    std::string name = ev::isUndefined(v) ? std::string("undefined") : ev::toUtf8(v);
    if (name.empty())
        ev::throwValue(hostMakeDomError("SyntaxError", "The token provided must not be empty."));
    for (char c : name) {
        if (std::isspace(static_cast<unsigned char>(c)))
            ev::throwValue(hostMakeDomError("InvalidCharacterError",
                                            "The token provided ('" + name +
                                                "') contains HTML space characters, which are not valid in tokens."));
    }
    return name;
}

// A view over the element's `data-*` attributes:
// The name mapping is the web's: `data-user-id` <-> `dataset.userId`.
std::string datasetKeyToAttr(const std::string& key) {
    return "data-" + dom::StyleProxy::camelToKebab(key);
}

bool datasetAttrToKey(const std::string& attr, std::string* out) {
    if (attr.size() <= 5 || attr.compare(0, 5, "data-") != 0) return false;
    *out = dom::StyleProxy::kebabToCamel(attr.substr(5));
    return true;
}

constexpr uint32_t kHostProxyTokenList = 0x544F4B4Cu;

struct TokenListState {
    StateRef st;
    std::string attr;
    TokenListState(HostNodeState* raw, std::string attrName)
        : st(raw), attr(std::move(attrName)) {}
};

TokenListState* tokenListStateOf(Value self) {
    return static_cast<TokenListState*>(hostProxyState(self, kHostProxyTokenList));
}

bool tokenListIndexKey(const std::string& key, size_t& out) {
    if (key.empty() || key.size() > 9) return false;
    for (char c : key)
        if (!std::isdigit(static_cast<unsigned char>(c))) return false;
    if (key.size() > 1 && key[0] == '0') return false;
    out = static_cast<size_t>(std::stoul(key));
    return true;
}

}  // namespace

Value makeDatasetObject(HostNodeState* raw) {
    StateRef st(raw);
    HostProxyTraps t;
    t.proto = domStringMapProto();
    t.get = [st](const std::string& key, Value& out) {
        if (!st->el) return false;
        const std::string attr = datasetKeyToAttr(key);
        if (!st->el->hasAttribute(attr)) return false;
        out = ev::fromUtf8(st->el->getAttribute(attr));
        return true;
    };
    t.set = [st](const std::string& key, Value v) {
        if (!st->el || ev::isObject(v)) return;
        st->el->setAttribute(datasetKeyToAttr(key),
                             ev::isUndefined(v) ? "undefined" : ev::toUtf8(v));
    };
    t.has = [st](const std::string& key) {
        return st->el && st->el->hasAttribute(datasetKeyToAttr(key));
    };
    t.ownKeys = [st]() {
        std::vector<std::string> keys;
        if (!st->el) return keys;
        for (const auto& [name, value] : st->el->attributes()) {
            (void)value;
            std::string key;
            if (datasetAttrToKey(name, &key)) keys.push_back(key);
        }
        return keys;
    };
    t.remove = [st](const std::string& key) {
        if (st->el) st->el->removeAttribute(datasetKeyToAttr(key));
    };
    return makeHostProxy(std::move(t));
}

void decorateDomTokenListProto(ObjectBuilder& b) {
    b.def("add", 1, [](Value self, std::span<const Value> a) -> Value {
        TokenListState* ts = tokenListStateOf(self);
        if (!ts) return ev::throwTypeError("Illegal invocation");
        if (!ts->st->el) return ev::undefined();
        std::vector<std::string> names;
        for (const Value& v : a) names.push_back(validToken(v));
        std::vector<std::string> list = tokensOf(ts->st->el, ts->attr);
        for (const std::string& name : names)
            if (std::find(list.begin(), list.end(), name) == list.end()) list.push_back(name);
        if (ts->st->el->hasAttribute(ts->attr) || !list.empty()) writeTokens(ts->st->el, ts->attr, list);
        return ev::undefined();
    });
    b.def("remove", 1, [](Value self, std::span<const Value> a) -> Value {
        TokenListState* ts = tokenListStateOf(self);
        if (!ts) return ev::throwTypeError("Illegal invocation");
        if (!ts->st->el) return ev::undefined();
        std::vector<std::string> names;
        for (const Value& v : a) names.push_back(validToken(v));
        std::vector<std::string> list = tokensOf(ts->st->el, ts->attr);
        for (const std::string& name : names)
            list.erase(std::remove(list.begin(), list.end(), name), list.end());
        if (ts->st->el->hasAttribute(ts->attr)) writeTokens(ts->st->el, ts->attr, list);
        return ev::undefined();
    });
    b.def("contains", 1, [](Value self, std::span<const Value> a) -> Value {
        TokenListState* ts = tokenListStateOf(self);
        if (!ts) return ev::throwTypeError("Illegal invocation");
        Value v = argAt(a, 0);
        if (!ts->st->el) return ev::fromBool(false);
        return ev::fromBool(hasToken(ts->st->el, ts->attr, ev::isUndefined(v) ? "undefined" : ev::toUtf8(v)));
    });
    b.def("toggle", 2, [](Value self, std::span<const Value> a) -> Value {
        TokenListState* ts = tokenListStateOf(self);
        if (!ts) return ev::throwTypeError("Illegal invocation");
        const std::string name = validToken(argAt(a, 0));
        if (!ts->st->el) return ev::fromBool(false);
        const bool present = hasToken(ts->st->el, ts->attr, name);
        const bool want = (a.size() > 1 && !ev::isUndefined(a[1])) ? ev::toBool(a[1]) : !present;
        if (want == present) return ev::fromBool(want);
        std::vector<std::string> list = tokensOf(ts->st->el, ts->attr);
        if (want) list.push_back(name);
        else list.erase(std::remove(list.begin(), list.end(), name), list.end());
        writeTokens(ts->st->el, ts->attr, list);
        return ev::fromBool(want);
    });
    b.def("replace", 2, [](Value self, std::span<const Value> a) -> Value {
        TokenListState* ts = tokenListStateOf(self);
        if (!ts) return ev::throwTypeError("Illegal invocation");
        const std::string oldName = validToken(argAt(a, 0));
        const std::string newName = validToken(argAt(a, 1));
        if (!ts->st->el) return ev::fromBool(false);
        std::vector<std::string> list = tokensOf(ts->st->el, ts->attr);
        auto it = std::find(list.begin(), list.end(), oldName);
        if (it == list.end()) return ev::fromBool(false);
        if (std::find(list.begin(), list.end(), newName) != list.end()) list.erase(it);
        else *it = newName;
        writeTokens(ts->st->el, ts->attr, list);
        return ev::fromBool(true);
    });
    b.def("supports", 1, [](Value self, std::span<const Value>) -> Value {
        if (!tokenListStateOf(self)) return ev::throwTypeError("Illegal invocation");
        return ev::throwTypeError("DOMTokenList has no supported tokens.");
    });
    b.def("item", 1, [](Value self, std::span<const Value> a) -> Value {
        TokenListState* ts = tokenListStateOf(self);
        if (!ts) return ev::throwTypeError("Illegal invocation");
        int idx = i32At(a, 0);
        std::vector<std::string> list = tokensOf(ts->st->el, ts->attr);
        if (idx < 0 || static_cast<size_t>(idx) >= list.size()) return ev::null();
        return ev::fromUtf8(list[static_cast<size_t>(idx)]);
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
                   Value v = argAt(a, 0);
                   if (ts->st->el)
                       ts->st->el->setAttribute(ts->attr, ev::isUndefined(v) ? "undefined" : ev::toUtf8(v));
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
    HostProxyTraps t;
    t.proto = domTokenListProto();
    t.kindTag = kHostProxyTokenList;
    t.state = ts;
    t.get = [ts](const std::string& key, Value& out) {
        size_t i = 0;
        if (!tokenListIndexKey(key, i)) return false;
        std::vector<std::string> list = tokensOf(ts->st->el, ts->attr);
        if (i >= list.size()) return false;
        out = ev::fromUtf8(list[i]);
        return true;
    };
    t.set = [ts](const std::string& key, Value v) {
        if (key == "value" && ts->st->el) {
            ts->st->el->setAttribute(ts->attr, ev::isUndefined(v) ? "undefined" : ev::toUtf8(v));
        }
    };
    t.has = [ts](const std::string& key) {
        size_t i = 0;
        return tokenListIndexKey(key, i) && i < tokensOf(ts->st->el, ts->attr).size();
    };
    t.ownKeys = [ts]() {
        std::vector<std::string> keys;
        const size_t n = tokensOf(ts->st->el, ts->attr).size();
        for (size_t i = 0; i < n; ++i) keys.push_back(std::to_string(i));
        return keys;
    };
    return makeHostProxy(std::move(t));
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
                   HostNodeState* st = hostNodeStateOfValue(self_);
                   const std::string names = ev::toUtf8(argAt(a, 0));
                   if (st && st->el) st->el->setAttribute("class", names);
                   return ev::undefined();
               });
    b.accessor("dataset",
               [](Value self_, std::span<const Value>) {
                   HostNodeState* st = hostNodeStateOfValue(self_);
                   if (!st) return ev::undefined();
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
