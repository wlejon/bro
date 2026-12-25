#include "bronze_host/host_fragment.h"

#include "bronze_host/bronze_host.h"
#include "bronze_host/host_element.h"
#include "bronze_host/host_runtime.h"
#include "dom/document.h"
#include "dom/element.h"
#include "engine/engine.h"

#include <span>

namespace bro::bronze_host {

namespace {

int hexDigit(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

std::string percentDecoded(const std::string& s) {
    std::string out;
    out.reserve(s.size());
    for (size_t i = 0; i < s.size(); ++i) {
        const int high = s[i] == '%' && i + 2 < s.size() ? hexDigit(s[i + 1]) : -1;
        const int low = high >= 0 ? hexDigit(s[i + 2]) : -1;
        if (low >= 0) {
            out += static_cast<char>(high * 16 + low);
            i += 2;
        } else {
            out += s[i];
        }
    }
    return out;
}

std::string fragmentOf(const std::string& url) {
    const size_t at = url.find('#');
    return at == std::string::npos ? std::string() : url.substr(at + 1);
}

dom::Element* named(dom::Document* doc, const std::string& name) {
    if (dom::Element* el = doc->getElementById(name)) return el;
    for (dom::Element* a : doc->querySelectorAll("a[name]"))
        if (a->getAttribute("name") == name) return a;
    return nullptr;
}

void scrollToTop(dom::Document* doc) {
    engine::Engine* eng = hostEngine();
    if (eng && doc == eng->document()) {
        scrollRootTo(0.0f, scrollIsSmooth(ev::undefined(), rootScrollerElement()));
    } else if (dom::Element* root = doc->documentElement()) {
        scrollElementTo(root, 0.0, 0.0, scrollIsSmooth(ev::undefined(), root));
    }
}

}  // namespace

dom::Element* fragmentTarget(dom::Document* doc, const std::string& url) {
    const std::string fragment = fragmentOf(url);
    if (fragment.empty()) return nullptr;
    if (dom::Element* el = named(doc, fragment)) return el;
    const std::string decoded = percentDecoded(fragment);
    return decoded == fragment ? nullptr : named(doc, decoded);
}

void updateFragmentTarget(dom::Document* doc, const std::string& url) {
    doc->setTargetElement(fragmentTarget(doc, url));
}

void scrollToFragment(dom::Document* doc, const std::string& url) {
    dom::Element* el = fragmentTarget(doc, url);
    doc->setTargetElement(el);
    if (!el) {
        std::string fragment = percentDecoded(fragmentOf(url));
        for (char& c : fragment)
            if (c >= 'A' && c <= 'Z') c = static_cast<char>(c + 32);
        if (fragment.empty() || fragment == "top") scrollToTop(doc);
        return;
    }
    const ev::Persistent self(hostElementValue(el));
    const ev::Persistent scroll(ev::getProperty(self.get(), "scrollIntoView"));
    if (!ev::isFunction(scroll.get())) return;
    const ev::CallResult r = ev::call(scroll.get(), self.get(), {});
    if (r.thrown) reportBronzeError("scrollIntoView", r.value);
}

}  // namespace bro::bronze_host
