#include "bronze_host/host_trusted_types.h"

#include "bronze_host/bronze_host.h"
#include "bronze_host/host_builder.h"
#include "bronze_host/host_compartment.h"
#include "bronze_host/host_js_modules.h"
#include "bronze_host/host_realm_link.h"
#include "bronze_host/host_runtime.h"
#include "dom/document.h"
#include "dom/element.h"
#include "util/string_utils.h"

#include <span>
#include <sstream>
#include <unordered_map>
#include <vector>

extern "C" void bro_trusted_types_main();

namespace bro::bronze_host {

namespace {

struct PagePolicy {
    const dom::Document* document = nullptr;
    uint32_t root = 0;  // its root's node id: a document may have a dead one's address
    bool required = false;
    std::string text;
    // Each `trusted-types` directive's words. A policy's name has to suit all.
    std::vector<std::vector<std::string>> names;
};

void readPolicy(const std::string& content, PagePolicy& out) {
    out.text += (out.text.empty() ? "" : ", ") + content;
    std::istringstream directives(content);
    std::string directive;
    while (std::getline(directives, directive, ';')) {
        std::istringstream words(directive);
        std::string name, word;
        words >> name;
        name = util::toLower(name);
        std::vector<std::string> rest;
        while (words >> word) rest.push_back(word);
        if (name == "trusted-types") out.names.push_back(std::move(rest));
        if (name != "require-trusted-types-for") continue;
        for (const std::string& w : rest) out.required = out.required || w == "'script'";
    }
}

template <typename Visit>
void eachChildElement(const dom::Element* parent, const char* tag, Visit visit) {
    if (!parent) return;
    for (const dom::Node* n : parent->childNodes()) {
        if (n->nodeType() != dom::NodeType::Element) continue;
        const auto* el = static_cast<const dom::Element*>(n);
        if (util::toLower(el->tagName()) == tag) visit(el);
    }
}

const PagePolicy& pagePolicy() {
    static std::unordered_map<uint64_t, PagePolicy> byRealm;  // the page's thread only
    PagePolicy& p = byRealm[currentCompartmentId()];
    const dom::Document* doc = currentHostDocument();
    const dom::Element* root = doc ? doc->documentElement() : nullptr;
    const uint32_t id = root ? root->nodeId() : 0;
    if (p.document == doc && p.root == id) return p;
    p = PagePolicy();
    p.document = doc;
    p.root = id;
    eachChildElement(root, "head", [&](const dom::Element* head) {
        eachChildElement(head, "meta", [&](const dom::Element* meta) {
            if (util::toLower(meta->getAttribute("http-equiv")) == "content-security-policy")
                readPolicy(meta->getAttribute("content"), p);
        });
    });
    return p;
}

bool required() { return onPageRealmThread() && pagePolicy().required; }

const char* typeName(TrustedKind kind) {
    return kind == TrustedKind::Html ? "TrustedHTML" : kind == TrustedKind::Script ? "TrustedScript" : "TrustedScriptURL";
}

// The string of a value a policy made, or what the default policy makes of
// any other.
std::string requiredText(Value value, TrustedKind kind, const char* sink) {
    const ev::Persistent given(value);
    // The module may not have been touched yet: it is what reports a refusal.
    (void)ev::globalValue("trustedTypes");
    if (hasRealmHook("trustedTypes")) {
        const ev::Persistent answer(ev::createObject());
        const ev::Persistent type(ev::fromUtf8(typeName(kind)));
        const ev::Persistent where(ev::fromUtf8(sink));
        const Value args[] = {given.get(), type.get(), where.get(), answer.get()};
        callRealmHook("trustedTypes", args);
        if (ev::toBool(ev::getProperty(answer.get(), "threw"))) ev::throwValue(ev::getProperty(answer.get(), "error"));
        const Value text = ev::getProperty(answer.get(), "text");
        if (ev::isString(text)) return ev::toUtf8(text);
    }
    ev::throwTypeError(std::string(sink) + ": this document requires a " + typeName(kind));
    return {};
}

}  // namespace

std::string trustedSinkText(Value value, TrustedKind kind, const char* sink) {
    return required() ? requiredText(value, kind, sink) : hostDomString(value);
}

std::string trustedSinkTextOrEmpty(Value value, TrustedKind kind, const char* sink) {
    if (ev::isNull(value) || ev::isUndefined(value)) return {};
    return trustedSinkText(value, kind, sink);
}

std::string trustedAttributeText(const dom::Element* el, const std::string& name, Value value) {
    if (!el || !required()) return hostDomString(value);
    const std::string attribute = util::toLower(name), tag = util::toLower(el->tagName());
    if (attribute.size() > 2 && attribute.compare(0, 2, "on") == 0)
        return requiredText(value, TrustedKind::Script, ("Element " + attribute).c_str());
    if (tag == "iframe" && attribute == "srcdoc") return requiredText(value, TrustedKind::Html, "HTMLIFrameElement srcdoc");
    if (tag == "script" && attribute == "src") return requiredText(value, TrustedKind::ScriptUrl, "HTMLScriptElement src");
    if (tag == "embed" && attribute == "src") return requiredText(value, TrustedKind::ScriptUrl, "HTMLEmbedElement src");
    if (tag == "object" && (attribute == "data" || attribute == "codebase"))
        return requiredText(value, TrustedKind::ScriptUrl, ("HTMLObjectElement " + attribute).c_str());
    return hostDomString(value);
}

std::string trustedCodeText(const std::string& source, const char* sink) {
    if (!required()) return source;
    const ev::Persistent text(ev::fromUtf8(source));
    return requiredText(text.get(), TrustedKind::Script, sink);
}

void installTrustedTypesModule() {
    const ev::Persistent global(ev::globalValue("globalThis").value);
    ObjectBuilder native;
    native.def("on", 1, [](Value, std::span<const Value> a) -> Value {
        setRealmHook("trustedTypes", argAt(a, 0));
        return ev::undefined();
    });
    // (): the page's policy, as written.
    native.def("policy", 0, [](Value, std::span<const Value>) -> Value {
        return ev::fromUtf8(onPageRealmThread() ? pagePolicy().text : std::string());
    });
    // (): the words of each of the page's `trusted-types` directives.
    native.def("names", 0, [](Value, std::span<const Value>) -> Value {
        const std::vector<std::vector<std::string>> names =
            onPageRealmThread() ? pagePolicy().names : std::vector<std::vector<std::string>>();
        return hostArrayOf(names.size(), [&names](size_t i) -> Value {
            const std::vector<std::string>& words = names[i];
            return hostArrayOf(words.size(), [&words](size_t k) -> Value { return ev::fromUtf8(words[k]); });
        });
    });
    ev::setProperty(global.get(), "__bro_trusted_types", native.get());
    ev::runEntry(bro_trusted_types_main);
    ev::deleteProperty(global.get(), "__bro_trusted_types");
    for (const char* name : {"trustedTypes", "TrustedHTML", "TrustedScript", "TrustedScriptURL", "TrustedTypePolicy",
                             "TrustedTypePolicyFactory", "SecurityPolicyViolationEvent"})
        adoptGlobalProperty(name);
}

}  // namespace bro::bronze_host
