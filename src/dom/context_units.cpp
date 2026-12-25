#include "dom/context_units.h"

#include "dom/document.h"
#include "dom/element.h"
#include "dom/element_ref_adapter.h"

#include "css/length.h"
#include "css/properties.h"
#include "css/units.h"
#include "layout/box.h"
#include "layout/formatting_context.h"

#include <algorithm>
#include <cstdlib>
#include <optional>
#include <string>
#include <string_view>

namespace bro::dom {

namespace {

using htmlayout::css::ComputedStyle;
using htmlayout::layout::TextMetrics;

thread_local TextMetrics* g_metrics = nullptr;
thread_local unsigned long long g_outside = 0;

const std::string& valueOf(const ComputedStyle* style, const char* prop) {
    if (style)
        if (const auto it = style->find(prop); it != style->end() && !it->second.empty()) return it->second;
    return htmlayout::css::initialValueRef(prop);
}

bool runsDown(std::string_view mode) { return mode.starts_with("vertical") || mode.starts_with("sideways"); }

// A font as a style has it (the initial one for none), and what is measured in it.
struct Font {
    const ComputedStyle* style;
    float size() const {
        const std::string& v = valueOf(style, "font-size");
        char* end = nullptr;
        const float n = std::strtof(v.c_str(), &end);
        return end != v.c_str() && n >= 0 ? n : 16.0f;
    }
    double line() const {
        const std::string& height = valueOf(style, "line-height");
        const float s = size();
        return g_metrics ? htmlayout::layout::resolveLineHeight(height, s, valueOf(style, "font-family"),
                                                                valueOf(style, "font-weight"), *g_metrics)
                         : htmlayout::layout::resolveLineHeight(height, s);
    }
    double measure(std::string_view what) const {
        const float s = size();
        const std::string &family = valueOf(style, "font-family"), &weight = valueOf(style, "font-weight");
        float px = 0;
        if (g_metrics && s > 0) {
            if (what == "cap") px = g_metrics->capHeight(family, s, weight);
            else if (what == "ex") px = g_metrics->xHeight(family, s, weight);
            else if (what == "ch") px = g_metrics->measureWidth("0", family, s, weight);
            else px = g_metrics->measureWidth("\xE6\xB0\xB4", family, s, weight);   // U+6C34, the water ideograph
        }
        if (px > 0) return px;
        return s * (what == "cap" ? 0.7 : what == "ic" ? 1.0 : 0.5);
    }
};

struct Units {
    Document& doc;
    Element* elem;
    bool ofBox;
    Font font;          // whose lh, cap, ic, ex and ch are meant
    Font root;          // and whose rlh and so on
    bool vertical;      // lines run down the page

    // The nearest container's content box along one side of the page; the
    // viewport's where there is none.
    double container(bool width) {
        ++g_outside;
        doc.cascade().noteContainerUnits();
        const htmlayout::css::ElementRef* at = ElementRefAdapter::getOrCreate(elem);
        if (!ofBox) at = at->parent();
        for (; at; at = at->parent()) {
            const std::string_view type = at->containerType();
            if (type.find("size") == std::string_view::npos) continue;
            if (type.find("inline-size") != std::string_view::npos) {
                std::string mode;
                at->computedStyleValue("writing-mode", mode);
                if (runsDown(mode) == width) continue;   // it has its block axis there
            }
            return width ? at->containerInlineSize() : at->containerBlockSize();
        }
        return viewport(width);
    }

    static double viewport(bool width) { return htmlayout::css::resolveSingleLength(width ? "100vw" : "100vh", 0, 16); }

    std::optional<double> px(std::string_view unit, bool exAndCh) {
        if (unit.starts_with("cq")) {
            const std::string_view side = unit.substr(2);
            if (side == "min") return std::min(container(true), container(false)) / 100;
            if (side == "max") return std::max(container(true), container(false)) / 100;
            return container(side == "w" || (side == "i" && !vertical) || (side == "b" && vertical)) / 100;
        }
        if (unit == "lh") return font.line();
        if (unit == "cap" || unit == "ic" || (exAndCh && (unit == "ex" || unit == "ch"))) return font.measure(unit);
        if (unit == "rlh") { ++g_outside; return root.line(); }
        if (unit == "rcap" || unit == "ric" || unit == "rex" || unit == "rch") {
            ++g_outside;
            return root.measure(unit.substr(1));
        }
        if (vertical) {
            if (unit.size() == 3) unit.remove_prefix(1);
            if (unit == "vi") return viewport(false) / 100;
            if (unit == "vb") return viewport(true) / 100;
        }
        return std::nullopt;
    }
};

Units unitsOf(Document& doc, Element* elem, bool ofBox, const ComputedStyle* font, const ComputedStyle& own) {
    const Element* const html = doc.documentElement();
    const ComputedStyle* root = html && (html != elem || ofBox) ? &html->computedStyle() : font;
    return Units{doc, elem, ofBox, Font{font}, Font{root}, runsDown(valueOf(&own, "writing-mode"))};
}

bool hasDigit(const std::string& v) {
    return std::any_of(v.begin(), v.end(), [](char c) { return c >= '0' && c <= '9'; });
}

}  // namespace

void StyleTextMetricsScope::use(TextMetrics* metrics) {
    if (metrics) g_metrics = metrics;
    else if (g_metrics == used_) g_metrics = nullptr;
    used_ = metrics;
}

unsigned long long outsideUnitUses() { return g_outside; }

void resolveFontUnits(Document& doc, Element* elem, ComputedStyle& style, const ComputedStyle* parentStyle, bool ofBox) {
    for (const char* prop : {"font-size", "line-height"}) {
        const auto it = style.find(prop);
        if (it == style.end() || !hasDigit(it->second)) continue;
        const bool size = it->first == "font-size";
        if (size ? it->second.ends_with("px") && it->second.find('(') == std::string::npos
                 : !htmlayout::css::hasElementUnit(it->second))
            continue;
        Units units = unitsOf(doc, elem, ofBox, parentStyle, style);
        htmlayout::css::rewriteUnits(it->second, [&](std::string_view unit) { return units.px(unit, size); });
    }
}

void resolveContextUnits(Document& doc, Element* elem, ComputedStyle& style, bool ofBox) {
    std::optional<Units> units;
    const bool vertical = runsDown(valueOf(&style, "writing-mode"));
    for (auto& [prop, value] : style) {
        if (ComputedStyle::isCustom(prop) || prop == "font-size" || prop == "line-height") continue;
        const bool spacing = prop == "letter-spacing" || prop == "word-spacing";
        const bool turned = vertical && hasDigit(value) &&
                            (value.find("vi") != std::string::npos || value.find("vb") != std::string::npos);
        if (!turned && !htmlayout::css::hasElementUnit(value) &&
            !(spacing && hasDigit(value) && !value.ends_with("px")))
            continue;
        if (!units) units.emplace(unitsOf(doc, elem, ofBox, &style, style));
        htmlayout::css::rewriteUnits(value, [&](std::string_view unit) { return units->px(unit, spacing); });
    }
}

}  // namespace bro::dom
