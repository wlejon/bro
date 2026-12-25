// The parser under js/sanitizer.js: markup is parsed into a document nothing in
// it runs in, and moved from there once it has been gone through.

#include "bronze_host/host_sanitizer.h"

#include "bronze_host/host_document.h"
#include "bronze_host/host_element.h"
#include "bronze_host/host_js_modules.h"
#include "bronze_host/host_node.h"
#include "bronze_host/host_shadow_dom.h"
#include "bronze_host/host_values.h"
#include "dom/declarative_shadow.h"
#include "dom/document.h"
#include "dom/element.h"
#include "dom/shadow_root.h"

#include <span>
#include <string>

extern "C" void bro_sanitizer_main();

namespace bro::bronze_host {

namespace {

// (context, html): an element like the context (of a shadow root, its host) in
// a document of its own, holding what `html` makes there.
Value parseFragment(Value, std::span<const Value> a) {
    const ev::Persistent context(argAt(a, 0));
    const std::string html = hostDomString(argAt(a, 1));
    const HostNodeState* st = hostNodeStateOfValue(context.get());
    const dom::Element* el = !st ? nullptr : st->shadowRoot ? st->shadowRoot->host() : st->el;
    if (!el) return ev::throwTypeError("setHTML: receiver is neither an Element nor a ShadowRoot");
    dom::Document* doc = newEmptyDocument();
    dom::Element* holder = doc->createElement(el->tagName());
    if (el->ns() != dom::Element::Namespace::HTML) holder->setNs(el->ns());
    dom::setHtmlUnsafe(holder, html);
    return hostElementValue(holder);
}

Value parseDocument(Value, std::span<const Value> a) {
    dom::Document* doc = parseIntoNewDocument(hostDomString(argAt(a, 0)));
    dom::attachDeclarativeShadowRoots(doc);
    doc->setContentType("text/html");
    return hostDocumentValue(doc);
}

}  // namespace

void installSanitizerModule() {
    const ev::Persistent global(ev::globalValue("globalThis").value);
    ObjectBuilder native;
    native.def("fragment", 2, parseFragment);
    native.def("document", 1, parseDocument);
    // (element): its shadow root, a closed one too, or null.
    native.def("shadowRoot", 1, [](Value, std::span<const Value> a) -> Value {
        const dom::Element* el = hostElementOf(argAt(a, 0));
        return el && el->shadowRoot() ? hostShadowRootValue(el->shadowRoot()) : ev::null();
    });
    ev::setProperty(global.get(), "__bro_sanitizer", native.get());
    ev::runEntry(bro_sanitizer_main);
    ev::deleteProperty(global.get(), "__bro_sanitizer");
    adoptGlobalProperty("Sanitizer");
    adoptGlobalProperty("__bro_set_html");
}

bool hasSanitizerOption(Value options) {
    return ev::isObject(options) && !ev::isUndefined(ev::getProperty(options, "sanitizer"));
}

Value setHtmlThroughSanitizer(Value target, Value html, Value options) {
    const ev::Persistent targetP(target), htmlP(html), optionsP(options);
    const ev::GlobalValue set = ev::globalValue("__bro_set_html");
    if (!set.found || !ev::isFunction(set.value)) return ev::undefined();
    const Value args[3] = {targetP.get(), htmlP.get(), optionsP.get()};
    const ev::CallResult r = ev::call(set.value, ev::undefined(), args);
    return r.thrown ? ev::throwValue(r.value) : r.value;
}

}  // namespace bro::bronze_host
