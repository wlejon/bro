#include "bronze_host/host_headless_internal.h"
#include "engine/engine.h"
#include "dom/document.h"
#include "dom/element.h"
#include "dom/element_geometry.h"
#include "dom/element_scroll.h"
#include "dom/text_node.h"
#include "dom/node.h"
#include "dom/shadow_root.h"
#include <cmath>
#include <cstdio>
#include <iomanip>
#include <sstream>
#include <string>

namespace bro::bronze_host {

namespace ev = bronze::embed;
using Value = bronze::Value;

namespace {

std::string fmtF(float v) {
    if (v == 0.0f) return "0";
    char buf[32];
    std::snprintf(buf, sizeof(buf), "%.2f", v);
    std::string s(buf);
    if (s.find('.') != std::string::npos) {
        while (s.back() == '0') s.pop_back();
        if (s.back() == '.') s.pop_back();
    }
    return s;
}

std::string fmtEdges(const htmlayout::layout::Edges& e) {
    if (e.top == e.right && e.right == e.bottom && e.bottom == e.left)
        return fmtF(e.top);
    if (e.top == e.bottom && e.left == e.right)
        return fmtF(e.top) + " " + fmtF(e.right);
    return fmtF(e.top) + " " + fmtF(e.right) + " " + fmtF(e.bottom) + " " + fmtF(e.left);
}

std::string elemDesc(bro::dom::Element* el) {
    std::string s = "<" + el->tagName();
    std::string id = el->id();
    if (!id.empty()) s += "#" + id;
    std::string cls = el->getAttribute("class");
    if (!cls.empty()) {
        std::istringstream iss(cls);
        std::string tok;
        while (iss >> tok) s += "." + tok;
    }
    s += ">";
    return s;
}

void absolutePos(bro::dom::Element* el, float& ax, float& ay) {
    auto& box = el->layoutBox();
    ax = box.contentRect.x - box.padding.left - box.border.left;
    ay = box.contentRect.y - box.padding.top - box.border.top;
    for (auto* lp = el->layoutParent(); lp; lp = lp->layoutParent()) {
        auto& pb = lp->layoutBox();
        ax += pb.contentRect.x - bro::dom::clampedScrollLeftOf(lp);
        ay += pb.contentRect.y - bro::dom::clampedScrollTopOf(lp);
    }
}

}  // namespace

// Shared with the agent control commands (host_control.cpp).
std::string buildInspectString(bro::dom::Element* el, bool verbose) {
    std::ostringstream out;
    auto& box = el->layoutBox();
    float ax, ay;
    absolutePos(el, ax, ay);

    out << elemDesc(el) << "\n";
    out << "  Box Model:\n";
    out << "    content:  " << fmtF(box.contentRect.width) << " x "
        << fmtF(box.contentRect.height) << "\n";
    out << "    padding:  " << fmtEdges(box.padding) << "\n";
    out << "    border:   " << fmtEdges(box.border) << "\n";
    out << "    margin:   " << fmtEdges(box.margin) << "\n";
    out << "    full:     " << fmtF(box.fullWidth()) << " x "
        << fmtF(box.fullHeight()) << "\n";

    out << "  Position:\n";
    out << "    relative: (" << fmtF(box.contentRect.x) << ", "
        << fmtF(box.contentRect.y) << ")\n";
    out << "    absolute: (" << fmtF(ax) << ", " << fmtF(ay) << ")\n";

    float scrollTop = el->scrollTopValue();
    float natH = box.naturalHeight + box.naturalTop;
    float scrollLeft = el->scrollLeftValue();
    float natW = box.naturalWidth + box.naturalLeft;
    const bool overflowsY = scrollTop != 0 || natH > box.contentRect.height + 0.5f;
    const bool overflowsX = scrollLeft != 0 || natW > box.contentRect.width + 0.5f;
    if (overflowsY || overflowsX) out << "  Scroll:\n";
    if (overflowsY) {
        out << "    scrollTop:    " << fmtF(scrollTop) << "\n";
        out << "    scrollHeight: " << fmtF(natH) << "\n";
        out << "    overflow:     " << fmtF(natH - box.contentRect.height) << "px hidden\n";
    }
    if (overflowsX) {
        out << "    scrollLeft:   " << fmtF(scrollLeft) << "\n";
        out << "    scrollWidth:  " << fmtF(natW) << "\n";
        out << "    overflow-x:   " << fmtF(natW - box.contentRect.width) << "px hidden\n";
    }

    if (box.textTruncated)
        out << "  Flags: text-truncated\n";

    auto& styles = el->computedStyle();
    if (!styles.empty()) {
        out << "  Computed Styles:\n";
        if (verbose) {
            std::vector<std::pair<std::string, std::string>> sorted(styles.begin(), styles.end());
            std::sort(sorted.begin(), sorted.end());
            for (auto& [k, v] : sorted) {
                out << "    " << k << ": " << v << "\n";
            }
        } else {
            static const char* keys[] = {
                "display", "position", "flex-direction", "justify-content", "align-items",
                "width", "height", "min-width", "min-height", "max-width", "max-height",
                "overflow", "overflow-x", "overflow-y",
                "color", "background-color", "background",
                "font-size", "font-family", "font-weight",
                "opacity", "visibility", "z-index", "transform",
                "box-sizing", "text-align", "vertical-align",
                "white-space", "text-overflow",
                "gap", "row-gap", "column-gap", "flex-wrap", "flex-grow", "flex-shrink",
                "grid-template-columns", "grid-template-rows",
            };
            for (auto* key : keys) {
                auto it = styles.find(key);
                if (it != styles.end() && !it->second.empty()) {
                    out << "    " << key << ": " << it->second << "\n";
                }
            }
        }
    }

    auto& inlineStyle = el->style();
    if (!inlineStyle.empty()) {
        out << "  Inline Styles:\n";
        out << "    " << inlineStyle.cssText() << "\n";
    }

    auto& attrs = el->attributes();
    bool hasExtra = false;
    for (auto& [k, v] : attrs) {
        if (k == "id" || k == "class" || k == "style") continue;
        if (!hasExtra) { out << "  Attributes:\n"; hasExtra = true; }
        out << "    " << k << "=\"" << v << "\"\n";
    }

    int elemCount = 0, textCount = 0;
    for (auto* child : el->childNodes()) {
        if (child->nodeType() == bro::dom::NodeType::Element) ++elemCount;
        else if (child->nodeType() == bro::dom::NodeType::Text) ++textCount;
    }
    out << "  Children: " << elemCount << " element" << (elemCount != 1 ? "s" : "")
        << ", " << textCount << " text node" << (textCount != 1 ? "s" : "") << "\n";

    if (el->hasShadow()) {
        auto* sr = el->shadowRoot();
        out << "  Shadow DOM: " << (sr->mode() == bro::dom::ShadowRoot::Mode::Open ? "open" : "closed") << "\n";
    }

    return out.str();
}

void buildTreeString(std::ostringstream& out, bro::dom::Element* el,
                     int depth, int maxDepth, const std::string& indent) {
    auto& box = el->layoutBox();
    float ax, ay;
    absolutePos(el, ax, ay);

    out << indent << elemDesc(el) << "  "
        << fmtF(box.fullWidth()) << "x" << fmtF(box.fullHeight())
        << " @ (" << fmtF(ax) << ", " << fmtF(ay) << ")";

    auto& styles = el->computedStyle();
    auto displayIt = styles.find("display");
    if (displayIt != styles.end() && displayIt->second != "block")
        out << " [" << displayIt->second << "]";
    auto posIt = styles.find("position");
    if (posIt != styles.end() && posIt->second != "static")
        out << " [" << posIt->second << "]";
    auto ovIt = styles.find("overflow");
    if (ovIt != styles.end() && ovIt->second != "visible")
        out << " [overflow:" << ovIt->second << "]";
    if (el->hasShadow())
        out << " [shadow]";

    out << "\n";

    if (depth >= maxDepth) return;

    std::string childIndent = indent + "  ";
    for (auto* child : el->composedChildNodes()) {
        if (child->nodeType() == bro::dom::NodeType::Element) {
            buildTreeString(out, static_cast<bro::dom::Element*>(child),
                           depth + 1, maxDepth, childIndent);
        } else if (child->nodeType() == bro::dom::NodeType::Text) {
            auto* text = static_cast<bro::dom::TextNode*>(child);
            std::string data = text->data();
            size_t start = data.find_first_not_of(" \t\n\r");
            if (start == std::string::npos) continue;
            size_t end = data.find_last_not_of(" \t\n\r");
            data = data.substr(start, end - start + 1);
            if (data.size() > 40) data = data.substr(0, 37) + "...";
            out << childIndent << "#text \"" << data << "\"\n";
        }
    }
}

void installHeadlessInspect(engine::Engine& engine) {
    // inspect(selector [, verbose])
    ev::registerGlobal("inspect", ev::makeFunction(
        [&engine](Value, std::span<const Value> a) -> Value {
            if (a.empty()) return ev::throwTypeError("inspect(selector [, verbose]) requires a selector");
            std::string selector = ev::toUtf8(a[0]);
            engine.flush();
            auto* el = engine.querySelector(selector);
            if (!el) {
                return ev::throwTypeError(std::string("inspect: no element matches '") + selector + "'");
            }
            bool verbose = a.size() >= 2 ? ev::toBool(a[1]) : false;
            std::string result = buildInspectString(el, verbose);
            return ev::fromUtf8(result);
        }, 1, "inspect"));

    // inspectTree(selector [, depth])
    ev::registerGlobal("inspectTree", ev::makeFunction(
        [&engine](Value, std::span<const Value> a) -> Value {
            if (a.empty()) return ev::throwTypeError("inspectTree(selector [, depth]) requires a selector");
            std::string selector = ev::toUtf8(a[0]);
            engine.flush();
            auto* el = engine.querySelector(selector);
            if (!el) {
                return ev::throwTypeError(std::string("inspectTree: no element matches '") + selector + "'");
            }
            int maxDepth = a.size() >= 2 ? satCast<int>(ev::toDouble(a[1])) : 3;
            std::ostringstream out;
            buildTreeString(out, el, 0, maxDepth, "");
            return ev::fromUtf8(out.str());
        }, 1, "inspectTree"));

    // computedStyle(selector [, property])
    ev::registerGlobal("computedStyle", ev::makeFunction(
        [&engine](Value, std::span<const Value> a) -> Value {
            if (a.empty()) return ev::throwTypeError("computedStyle(selector [, property]) requires a selector");
            std::string selector = ev::toUtf8(a[0]);
            engine.flush();
            auto* el = engine.querySelector(selector);
            if (!el) {
                return ev::throwTypeError(std::string("computedStyle: no element matches '") + selector + "'");
            }
            auto& styles = el->computedStyle();
            if (a.size() >= 2 && ev::isString(a[1])) {
                std::string prop = ev::toUtf8(a[1]);
                auto it = styles.find(prop);
                if (it != styles.end()) return ev::fromUtf8(it->second);
                return ev::fromUtf8("");
            }
            ev::Persistent obj(ev::createObject());
            for (auto& [k, v] : styles) {
                ev::Persistent val(ev::fromUtf8(v));
                obj.set(ev::setProperty(obj.get(), k, val.get()));
            }
            return obj.get();
        }, 1, "computedStyle"));

    // elements(selector)
    ev::registerGlobal("elements", ev::makeFunction(
        [&engine](Value, std::span<const Value> a) -> Value {
            if (a.empty()) return ev::throwTypeError("elements(selector) requires a selector");
            std::string selector = ev::toUtf8(a[0]);
            engine.flush();
            auto* doc = engine.document();
            if (!doc || !doc->documentElement()) {
                return ev::fromUtf8("(no document)\n");
            }
            auto results = doc->documentElement()->querySelectorAll(selector);
            std::ostringstream out;
            out << results.size() << " match" << (results.size() != 1 ? "es" : "") << ":\n";
            for (size_t i = 0; i < results.size(); ++i) {
                auto* el = results[i];
                auto& box = el->layoutBox();
                float ax, ay;
                absolutePos(el, ax, ay);
                out << "  [" << i << "] " << elemDesc(el) << "  "
                    << fmtF(box.fullWidth()) << "x" << fmtF(box.fullHeight())
                    << " @ (" << fmtF(ax) << ", " << fmtF(ay) << ")\n";
            }
            return ev::fromUtf8(out.str());
        }, 1, "elements"));

    // inspectOverlay(panelName, selector [, verbose])
    ev::registerGlobal("inspectOverlay", ev::makeFunction(
        [&engine](Value, std::span<const Value> a) -> Value {
            if (a.size() < 2) return ev::throwTypeError("inspectOverlay(panelName, selector [, verbose])");
            std::string panel = ev::toUtf8(a[0]);
            std::string selector = ev::toUtf8(a[1]);
            auto* el = engine.overlayQuerySelector(panel, selector);
            if (!el) {
                return ev::throwTypeError(std::string("inspectOverlay: no element matches '") + selector +
                                          "' in panel '" + panel + "'");
            }
            bool verbose = a.size() >= 3 ? ev::toBool(a[2]) : false;
            std::string result = buildInspectString(el, verbose);
            return ev::fromUtf8(result);
        }, 2, "inspectOverlay"));

    // inspectOverlayTree(panelName, selector [, depth])
    ev::registerGlobal("inspectOverlayTree", ev::makeFunction(
        [&engine](Value, std::span<const Value> a) -> Value {
            if (a.size() < 2) return ev::throwTypeError("inspectOverlayTree(panelName, selector [, depth])");
            std::string panel = ev::toUtf8(a[0]);
            std::string selector = ev::toUtf8(a[1]);
            auto* el = engine.overlayQuerySelector(panel, selector);
            if (!el) {
                return ev::throwTypeError(std::string("inspectOverlayTree: no element matches '") + selector +
                                          "' in panel '" + panel + "'");
            }
            int maxDepth = a.size() >= 3 ? satCast<int>(ev::toDouble(a[2])) : 3;
            std::ostringstream out;
            buildTreeString(out, el, 0, maxDepth, "");
            return ev::fromUtf8(out.str());
        }, 2, "inspectOverlayTree"));

    // overlayPanels()
    ev::registerGlobal("overlayPanels", ev::makeFunction(
        [&engine](Value, std::span<const Value>) -> Value {
            auto names = engine.overlayPanelNames();
            ev::CallResult parsed = ev::parseJson("[]");
            ev::Persistent arr{parsed.value};
            for (uint32_t i = 0; i < names.size(); ++i) {
                ev::Persistent s{ev::fromUtf8(names[i])};
                arr.set(ev::setElement(arr.get(), i, s.get()));
            }
            return arr.get();
        }, 0, "overlayPanels"));

}

} // namespace bro::bronze_host
