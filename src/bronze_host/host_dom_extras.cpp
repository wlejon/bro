// `__bro_dom_extras`: the host half of js/dom_extras.js (Highlight,
// CSS.highlights, StaticRange, caretPositionFromPoint, EyeDropper,
// Document.parseHTMLUnsafe) and js/xpath.js:
//
//   newHighlight()                      a dom::Highlight, as a handle
//   addRange(h, range)                  a live Range; its key, or 0 for no Range
//   addStatic(h, node, off, node, off)  a static range; its key
//   removeRange(h, key), clearRanges(h)
//   setType(h, type), setPriority(h, n)
//   register(name, h), unregister(name), clearRegistry()
//                                       the running document's CSS.highlights
//   hasRegistry()                       whether that document has had a highlight
//                                       registered (a reload brings a new one)
//   caretFromPoint(x, y)                {node, offset, control} or null
//   pixel(x, y)                         the window's colour there, 0xRRGGBB, or null
//   parseHTMLUnsafe(html, options)      a new document
//   treeVersion(node)                   a number that differs once the node's
//                                       document has been changed
//   isNode, following, position...      js/traversal.js's (host_traversal.cpp)

#include "bronze_host/host_builder.h"
#include "bronze_host/host_class.h"
#include "bronze_host/host_document.h"
#include "bronze_host/host_element.h"
#include "bronze_host/host_globals_internal.h"
#include "bronze_host/host_js_modules.h"
#include "bronze_host/host_node.h"
#include "bronze_host/host_range.h"
#include "bronze_host/host_runtime.h"
#include "bronze_host/host_sanitizer.h"
#include "bronze_host/host_trusted_types.h"
#include "bronze_host/host_values.h"

#include "dom/control_state.h"
#include "dom/declarative_shadow.h"
#include "dom/document.h"
#include "dom/element.h"
#include "dom/highlight_registry.h"
#include "dom/range.h"
#include "dom/text_node.h"
#include "dom/text_offsets.h"
#include "engine/engine.h"
#include "layout/el_input.h"
#include "layout/el_textarea.h"
#include "layout/selection_geometry.h"
#include "layout/shaped_text_metrics.h"

#include <algorithm>
#include <cstdint>
#include <iterator>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace bro::bronze_host {

namespace {

// ---- highlights ------------------------------------------------------------

using HighlightRef = std::shared_ptr<dom::Highlight>;

HostClass g_highlightHandleClass;

HighlightRef highlightOf(std::span<const Value> a, size_t i) {
    auto* ref = static_cast<HighlightRef*>(g_highlightHandleClass.unwrap(argAt(a, i)));
    return ref ? *ref : nullptr;
}

void defineHighlightHooks(ObjectBuilder& b) {
    b.def("newHighlight", 0, [](Value, std::span<const Value>) -> Value {
        return g_highlightHandleClass.createInstance(std::make_unique<HighlightRef>(std::make_shared<dom::Highlight>()));
    });
    b.def("addRange", 2, [](Value, std::span<const Value> a) -> Value {
        const HighlightRef h = highlightOf(a, 0);
        std::shared_ptr<dom::Range> range = hostSharedRangeOf(argAt(a, 1));
        return ev::fromDouble(h && range ? h->addLive(std::move(range)) : 0u);
    });
    b.def("addStatic", 5, [](Value, std::span<const Value> a) -> Value {
        const HighlightRef h = highlightOf(a, 0);
        if (!h) return ev::fromDouble(0);
        return ev::fromDouble(h->addStatic(hostNodeOf(argAt(a, 1)), i32At(a, 2), hostNodeOf(argAt(a, 3)), i32At(a, 4)));
    });
    b.def("removeRange", 2, [](Value, std::span<const Value> a) -> Value {
        if (const HighlightRef h = highlightOf(a, 0)) h->remove(u32At(a, 1));
        return ev::undefined();
    });
    b.def("clearRanges", 1, [](Value, std::span<const Value> a) -> Value {
        if (const HighlightRef h = highlightOf(a, 0)) h->clear();
        return ev::undefined();
    });
    b.def("setType", 2, [](Value, std::span<const Value> a) -> Value {
        const HighlightRef h = highlightOf(a, 0);
        if (!h) return ev::undefined();
        const std::string type = ev::toUtf8(argAt(a, 1));
        h->setType(type == "spelling-error"  ? dom::HighlightType::SpellingError
                   : type == "grammar-error" ? dom::HighlightType::GrammarError
                                             : dom::HighlightType::Highlight);
        return ev::undefined();
    });
    b.def("setPriority", 2, [](Value, std::span<const Value> a) -> Value {
        if (const HighlightRef h = highlightOf(a, 0)) h->setPriority(i32At(a, 1));
        return ev::undefined();
    });
    b.def("register", 2, [](Value, std::span<const Value> a) -> Value {
        const HighlightRef h = highlightOf(a, 1);
        dom::Document* doc = currentHostDocument();
        if (h && doc) dom::HighlightRegistry::of(doc).set(ev::toUtf8(argAt(a, 0)), h);
        return ev::undefined();
    });
    b.def("unregister", 1, [](Value, std::span<const Value> a) -> Value {
        if (auto* reg = dom::HighlightRegistry::find(currentHostDocument())) reg->erase(ev::toUtf8(argAt(a, 0)));
        return ev::undefined();
    });
    b.def("clearRegistry", 0, [](Value, std::span<const Value>) -> Value {
        if (auto* reg = dom::HighlightRegistry::find(currentHostDocument())) reg->clear();
        return ev::undefined();
    });
    b.def("hasRegistry", 0, [](Value, std::span<const Value>) -> Value {
        return ev::fromBool(dom::HighlightRegistry::find(currentHostDocument()) != nullptr);
    });
}

// ---- the caret at a point ----------------------------------------------------

struct CaretHit {
    dom::Node* node = nullptr;
    int offset = 0;  // UTF-16 units, or a child index
    bool control = false;
};

// A text field's text, which its offsets count in.
std::string fieldText(dom::Element* el) { return dom::editText(el); }

// An element with a picture or a control for content: a caret stands beside
// it, never in it.
bool isAtomic(const dom::Element* el) {
    if (el->replacedControl()) return true;
    static constexpr std::string_view kAtoms[] = {"IMG", "CANVAS", "VIDEO", "AUDIO", "IFRAME", "BR", "HR", "SVG",
                                                  "INPUT", "TEXTAREA", "SELECT", "OBJECT", "EMBED"};
    const std::string& tag = el->tagName();
    return std::find(std::begin(kAtoms), std::end(kAtoms), std::string_view(tag)) != std::end(kAtoms);
}

CaretHit caretAt(engine::Engine* e, dom::Document* doc, float x, float y) {
    if (!(x >= 0.0f && y >= 0.0f && x < static_cast<float>(e->contentWidth()) && y < static_cast<float>(e->contentHeight())))
        return {};
    e->flushLayoutForRead(doc);
    const float docY = y + e->viewportScrollY();
    dom::Element* hit = e->hitTest(x, docY);
    if (!hit) hit = doc->documentElement();
    if (!hit) return {};

    if (auto* input = hit->inputControl(); input && input->isTextType(hit))
        return {hit, dom::utf8ByteToUtf16(fieldText(hit), input->caretIndexFromPoint(x, y)), true};
    if (auto* area = hit->textareaControl())
        return {hit, dom::utf8ByteToUtf16(fieldText(hit), area->caretIndexFromPoint(x, y)), true};

    dom::Node* parent = hit->parentNode();
    if (isAtomic(hit) && parent) {
        const auto& kids = parent->childNodes();
        return {parent, static_cast<int>(std::find(kids.begin(), kids.end(), hit) - kids.begin()), false};
    }
    if (layout::ShapedTextMetrics* metrics = e->textMetrics()) {
        const layout::TextHit text = layout::hitTestText(doc, x, docY, *metrics, hit);
        if (text.textNode) return {text.textNode, dom::nodeOffsetToUtf16(text.textNode, text.srcOffset), false};
    }
    return {hit, 0, false};
}

// ---- the version of a tree -----------------------------------------------------

constexpr const char* kTreeVersion = "treeVersion";

void countMutation(dom::Document* doc, const dom::Document::MutationNotice&) {
    const auto it = doc->hostSlots().find(kTreeVersion);
    if (it != doc->hostSlots().end()) ++*static_cast<uint64_t*>(it->second.get());
}

// Counted from the first time a document is asked for it, so a document no
// program iterates pays nothing.
uint64_t treeVersion(dom::Document* doc) {
    auto& slot = doc->hostSlots()[kTreeVersion];
    if (!slot) {
        slot = std::make_shared<uint64_t>(0);
        doc->addMutationObserver(&countMutation);
    }
    return *static_cast<uint64_t*>(slot.get());
}

}  // namespace

void installDomExtrasHooks() {
    g_highlightHandleClass.install("HighlightHandle", 0, nullptr, nullptr, /*global=*/false);

    ObjectBuilder b;
    defineHighlightHooks(b);
    installTraversalHooks(b);

    b.def("caretFromPoint", 2, [](Value, std::span<const Value> a) -> Value {
        engine::Engine* e = hostEngine();
        dom::Document* doc = currentHostDocument();
        if (!e || !doc || doc != e->document()) return ev::null();
        const CaretHit hit = caretAt(e, doc, static_cast<float>(numAt(a, 0)), static_cast<float>(numAt(a, 1)));
        if (!hit.node) return ev::null();
        ObjectBuilder o;
        o.set("node", hostNodeValue(hit.node));
        o.set("offset", ev::fromDouble(hit.offset));
        o.set("control", ev::fromBool(hit.control));
        return o.get();
    });

    b.def("pixel", 2, [](Value, std::span<const Value> a) -> Value {
        engine::Engine* e = hostEngine();
        if (!e) return ev::null();
        const std::vector<uint8_t> px = e->capturePixels();
        const int w = e->framePixelWidth(), h = e->framePixelHeight();
        if (w <= 0 || h <= 0 || px.size() < static_cast<size_t>(w) * static_cast<size_t>(h) * 4) return ev::null();
        const double scale = e->renderScale();
        const int dx = satCast<int>((numAt(a, 0) + e->contentLeft() + 0.5) * scale);
        const int dy = satCast<int>((numAt(a, 1) + e->contentTop() + 0.5) * scale);
        const size_t at = (static_cast<size_t>(std::clamp(dy, 0, h - 1)) * static_cast<size_t>(w) +
                           static_cast<size_t>(std::clamp(dx, 0, w - 1))) * 4;
        return ev::fromDouble((px[at] << 16) | (px[at + 1] << 8) | px[at + 2]);
    });

    b.def("parseHTMLUnsafe", 1, [](Value, std::span<const Value> a) -> Value {
        const std::string html = trustedSinkText(argAt(a, 0), TrustedKind::Html, "Document parseHTMLUnsafe");
        if (hasSanitizerOption(argAt(a, 1))) {
            const ev::Persistent text(ev::fromUtf8(html));
            return setHtmlThroughSanitizer(ev::null(), text.get(), argAt(a, 1));
        }
        dom::Document* doc = parseIntoNewDocument(html);
        dom::attachDeclarativeShadowRoots(doc);
        doc->setContentType("text/html");
        return hostDocumentValue(doc);
    });

    b.def("treeVersion", 1, [](Value, std::span<const Value> a) -> Value {
        dom::Node* n = hostNodeOf(argAt(a, 0));
        dom::Document* doc = n ? n->document() : nullptr;
        return ev::fromDouble(doc ? static_cast<double>(treeVersion(doc)) : 0.0);
    });

    ev::registerGlobal("__bro_dom_extras", b.get());
}

}  // namespace bro::bronze_host
