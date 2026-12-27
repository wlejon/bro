// The content widths of bro.verify.proveLayout's items as functions of the font scale F.
//
// htmlayout measures an item's min- and max-content over a copy of its layout nodes whose
// fonts are F times as large, so text, em lengths, letter-spacing, icons and nested boxes
// each count for what they are. Such a width is made of sums and maxima of lengths linear in
// F, so it is convex, and a convex function that meets its chord between the ends is that
// chord: a measurement at each end and one between them show it linear over the whole range.
// What would make it other than convex (a maximum width, a ratio, min()) is reported.

#include "bronze_host/host_verify_layout_internal.h"

#include "bronze_host/host_runtime.h"
#include "css/computed_style.h"
#include "dom/document.h"
#include "dom/layout_node_adapter.h"
#include "engine/engine.h"
#include "layout/flex_items.h"
#include "layout/formatting_context.h"
#include "layout/shaped_text_metrics.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <memory>
#include <string_view>
#include <vector>

namespace bro::bronze_host::verify_layout_detail {

namespace {

using htmlayout::layout::LayoutNode;

// How a length written in CSS goes with the font.
enum class FontPart { None, All, Unclear };

FontPart fontPartOfText(std::string_view css) {
    bool scales = false, fixed = false;
    for (size_t i = 0; i < css.size();) {
        const char c = css[i];
        const bool digit = std::isdigit(static_cast<unsigned char>(c)) != 0;
        if (!digit) {
            // (A function or a keyword: calc(), var(), inherit.)
            if (std::isalpha(static_cast<unsigned char>(c))) return css == "normal" ? FontPart::None : FontPart::Unclear;
            ++i;
            continue;
        }
        while (i < css.size() && (std::isdigit(static_cast<unsigned char>(css[i])) || css[i] == '.')) ++i;
        std::string unit;
        while (i < css.size() && std::isalpha(static_cast<unsigned char>(css[i])))
            unit += static_cast<char>(std::tolower(static_cast<unsigned char>(css[i++])));
        (isFontUnit(unit) ? scales : fixed) = true;
    }
    return scales && fixed ? FontPart::Unclear : scales ? FontPart::All : FontPart::None;
}

// Whether the spacing an element has in px was written in a unit of the font, by it or by the
// ancestor it has it from.
FontPart spacingFontPart(dom::Element* el, const char* prop) {
    dom::Document* doc = el->document();
    for (const dom::Element* e = el; doc && e; e = doc->styleParentOf(e)) {
        const auto said = doc->explainStyle(const_cast<dom::Element*>(e), prop);
        if (!said.empty()) return fontPartOfText(said.front().gives);
    }
    return FontPart::None;
}

// The lengths along the line a content width is made of.
constexpr const char* kLineProps[] = {"width", "min-width", "max-width", "flex-basis", "column-gap", "text-indent",
                                      "padding-left", "padding-right", "margin-left", "margin-right"};

// Whether some CSS has a length in a unit of the font's metrics (2ch). Those are px once the
// style is computed, unlike em and rem.
bool hasMetricUnits(std::string_view css) {
    for (size_t i = 1; i < css.size(); ++i) {
        if (!std::isalpha(static_cast<unsigned char>(css[i])) || !std::isdigit(static_cast<unsigned char>(css[i - 1]))) continue;
        std::string unit;
        for (; i < css.size() && std::isalpha(static_cast<unsigned char>(css[i])); ++i)
            unit += static_cast<char>(std::tolower(static_cast<unsigned char>(css[i])));
        if (unit != "em" && unit != "rem" && isFontUnit(unit)) return true;
    }
    return false;
}

bool pageHasMetricUnits(const dom::Element* el) {
    for (const std::string& sheet : el->document()->cascadeSheetSources())
        if (hasMetricUnits(sheet)) return true;
    return false;
}

// How an element's own length goes with the font, where its computed px do not say.
FontPart metricFontPart(dom::Element* el, const char* prop, bool pageHas) {
    if (!pageHas && !hasMetricUnits(el->style().cssText())) return FontPart::None;
    const auto said = el->document()->explainStyle(el, prop);
    if (said.empty() || !hasMetricUnits(said.front().gives)) return FontPart::None;
    return fontPartOfText(said.front().gives);
}

struct Scale {
    double F;
    bool metricUnits;    // the page's sheets have some
    std::string& why;    // what the measurement cannot stand for
    const LayoutNode* only = nullptr;   // a container's text, to see it with that alone
};

// A layout node seen with every font F times as large. It has a box and caches of its own, so
// measuring it leaves the page's layout alone.
class ScaledNode final : public LayoutNode {
public:
    ScaledNode(const LayoutNode* of, LayoutNode* parent, const Scale& by)
        : of_(of), parent_(parent), style_(of->isTextNode() ? parent->computedStyle() : of->computedStyle()) {
        auto* a = static_cast<const dom::LayoutNodeAdapter*>(of);
        if (!of->isTextNode()) {
            scale("font-size", by.F);
            for (const char* p : {"letter-spacing", "word-spacing"}) {
                if (parsePx(value(p), 0.0) == 0.0) continue;
                const FontPart part = a->element() ? spacingFontPart(a->element(), p) : FontPart::Unclear;
                if (part == FontPart::All) scale(p, by.F);
                if (part == FontPart::Unclear) say(by.why, std::string(p) + " that is not plainly px or a share of the font");
            }
            for (const char* p : kLineProps) {
                const FontPart part = a->element() ? metricFontPart(a->element(), p, by.metricUnits) : FontPart::None;
                if (part == FontPart::All) scale(p, by.F);
                if (part == FontPart::Unclear) say(by.why, std::string(p) + ": " + value(p) + " from a unit of the font");
            }
            if (inside_ || !by.only) refuse(a, by.why);
        }
        for (LayoutNode* c : of->children())
            if (inside_ || !by.only || c == by.only) add(kids_, c, by);
        if (!of->isTextNode() && !by.only) {
            if (LayoutNode* p = of->pseudoBefore()) before_ = std::make_unique<ScaledNode>(p, this, by);
            if (LayoutNode* p = of->pseudoAfter()) after_ = std::make_unique<ScaledNode>(p, this, by);
        }
    }

    std::string_view tagName() const override { return of_->tagName(); }
    bool isTextNode() const override { return of_->isTextNode(); }
    std::string_view textContent() const override { return of_->textContent(); }
    LayoutNode* parent() const override { return parent_; }
    std::span<LayoutNode* const> children() const override { return {view_.data(), view_.size()}; }
    const htmlayout::css::ComputedStyle& computedStyle() const override { return style_; }
    std::string_view attribute(std::string_view name) const override { return of_->attribute(name); }
    bool intrinsicSize(float& w, float& h, float maxWidth) const override { return of_->intrinsicSize(w, h, maxWidth); }
    bool hasIntrinsicRatio() const override { return of_->hasIntrinsicRatio(); }
    LayoutNode* pseudoBefore() const override { return before_.get(); }
    LayoutNode* pseudoAfter() const override { return after_.get(); }

private:
    void add(std::vector<std::unique_ptr<ScaledNode>>& to, LayoutNode* c, const Scale& by) {
        to.push_back(std::make_unique<ScaledNode>(c, this, by));
        view_.push_back(to.back().get());
    }

    std::string value(const char* prop) const {
        const auto it = style_.find(prop);
        return it == style_.end() ? std::string() : it->second;
    }

    void scale(const char* prop, double F) {
        const auto it = style_.find(prop);
        const double px = it == style_.end() ? 16.0 : parsePx(it->second, 16.0);
        char buf[48];
        std::snprintf(buf, sizeof(buf), "%.6gpx", px * F);
        style_[prop] = buf;
    }

    static void say(std::string& why, const std::string& what) { if (why.empty()) why = what; }

    // What makes a width more, or less, than sums and maxima of its parts.
    void refuse(const dom::LayoutNodeAdapter* a, std::string& why) const {
        const std::string display = value("display");
        if (display == "none") return;
        float w = 0, h = 0;
        if (of_->intrinsicSize(w, h, 0.0f) && !of_->hasIntrinsicRatio()) {
            const std::string own = value("width");
            if (own.empty() || own == "auto") say(why, "a <" + std::string(of_->tagName()) + "> sized by its font");
        }
        if (display.find("table") != std::string::npos) say(why, "a table");
        if (const std::string v = value("writing-mode"); !v.empty() && v != "horizontal-tb") say(why, "writing-mode " + v);
        if (const std::string v = value("aspect-ratio"); !v.empty() && v != "auto") say(why, "an aspect-ratio");
        if (parent_ && inside_) {
            if (const std::string v = value("max-width"); !v.empty() && v != "none" && v.find('%') == std::string::npos)
                say(why, "max-width: " + v + " inside it");
        }
        for (const char* p : kLineProps) {
            const std::string v = value(p);
            if (v.find("min(") != std::string::npos || v.find("clamp(") != std::string::npos) say(why, std::string(p) + ": " + v);
        }
        if (value("grid-template-columns").find("auto-fi") != std::string::npos) say(why, "auto-fill / auto-fit columns inside it");
        if (a->element() && (of_->partStyle(1) || of_->partStyle(2))) say(why, "a ::first-letter or ::first-line style");
    }

    const LayoutNode* of_;
    LayoutNode* parent_;
    // (The item itself is held to its own maximum by the model.)
    bool inside_ = dynamic_cast<ScaledNode*>(parent_) != nullptr;
    htmlayout::css::ComputedStyle style_;
    std::vector<std::unique_ptr<ScaledNode>> kids_;
    std::vector<LayoutNode*> view_;
    std::unique_ptr<ScaledNode> before_, after_;
};

LayoutNode* findLayoutNode(LayoutNode* n, const dom::Element* el, int depth) {
    if (!n || depth > 256) return nullptr;
    auto* a = static_cast<dom::LayoutNodeAdapter*>(n);
    if (!a->isTextNode() && a->element() == el) return n;
    for (auto* c : n->children()) {
        if (auto* r = findLayoutNode(c, el, depth + 1)) return r;
    }
    return nullptr;
}

}  // namespace

bool isFontUnit(const std::string& unit) {
    for (const char* u : {"em", "rem", "ch", "rch", "ex", "rex", "ic", "ric", "cap", "rcap", "lh", "rlh"})
        if (unit == u) return true;
    return false;
}

LayoutNode* layoutNodeOf(const dom::Element* el) {
    const dom::Document* doc = el->document();
    return doc ? findLayoutNode(const_cast<dom::Document*>(doc)->layoutRoot(), el, 0) : nullptr;
}

std::string metricLengthOf(dom::Element* el) {
    const bool pageHas = pageHasMetricUnits(el);
    for (const char* p : kLineProps)
        if (metricFontPart(el, p, pageHas) != FontPart::None) return p;
    return {};
}

Lin spacingOf(dom::Element* el, const char* prop, std::string& why) {
    const double px = parsePx(compStyle(el, prop), 0.0);
    if (px == 0.0) return {};
    const FontPart part = spacingFontPart(el, prop);
    if (part == FontPart::Unclear && why.empty()) why = std::string(prop) + " that is not plainly px or a share of the font";
    return part == FontPart::All ? Lin{0.0, 0.0, px} : constLin(px);
}

namespace {

// Two widths, measured by `at` (the font scale, the two), as the linear functions they are.
bool linearWidths(const LayoutProveConfig& cfg, const double (&live)[2], const std::function<void(double, double (&)[2])>& at,
                  Lin& minC, Lin& maxC, std::string& why) {
    minC = constLin(live[0]);
    maxC = constLin(live[1]);
    // (The page itself is laid out at 1, where the model is held against it.)
    const double lo = std::min(1.0, cfg.fontScaleMin), hi = std::max(1.0, cfg.fontScaleMax);
    if (hi - lo < 1e-9) return true;
    double at1[2], atLo[2], atMid[2], atHi[2];
    at(1.0, at1);
    if (!why.empty()) return false;
    at(lo, atLo);
    at(0.5 * (lo + hi), atMid);
    at(hi, atHi);
    Lin* const out[2] = {&minC, &maxC};
    for (int k = 0; k < 2; ++k) {
        constexpr double kLinear = 0.25;   // px: glyph advances are rounded a little at each size
        if (std::abs(at1[k] - live[k]) > kLinear) {
            why = "content whose width at another font size is not known";
            return false;
        }
        if (std::abs(atMid[k] - 0.5 * (atLo[k] + atHi[k])) > kLinear) {
            why = k == 0 ? "content whose widest word or box is another as the font grows"
                         : "content whose widest line is another as the font grows";
            return false;
        }
        const double slope = (atHi[k] - atLo[k]) / (hi - lo);
        *out[k] = Lin{atLo[k] - slope * lo, 0.0, slope};
    }
    return true;
}

float rootFontPx(const dom::Element* el) {
    const float set = el->document()->layoutRoot()->cachedRootFontSize;
    return set > 0.0f ? set : 16.0f;
}

}  // namespace

bool contentWidths(dom::Element* el, const LayoutProveConfig& cfg, Lin& minC, Lin& maxC, std::string& why) {
    auto* eng = hostEngine();
    LayoutNode* node = layoutNodeOf(el);
    if (!eng || !eng->textMetrics() || !node) {
        why = "no layout";
        return false;
    }
    auto& metrics = *eng->textMetrics();
    const double live[2] = {htmlayout::layout::computeMinContentWidth(node, metrics),
                            htmlayout::layout::computeMaxContentWidth(node, metrics)};
    if (!std::isfinite(live[0]) || !std::isfinite(live[1])) {
        why = "no content width";
        return false;
    }
    const float rem = rootFontPx(el);
    const bool metricUnits = pageHasMetricUnits(el);
    return linearWidths(cfg, live, [&](double F, double (&out)[2]) {
        ScaledNode scaled(node, node->parent(), Scale{F, metricUnits, why});
        htmlayout::layout::setRootFontSize(static_cast<float>(rem * F));
        out[0] = htmlayout::layout::computeMinContentWidth(&scaled, metrics);
        out[1] = htmlayout::layout::computeMaxContentWidth(&scaled, metrics);
        htmlayout::layout::setRootFontSize(rem);
    }, minC, maxC, why);
}

bool textItemWidths(dom::Element* container, const LayoutNode* text, const LayoutProveConfig& cfg, Lin& word, Lin& line,
                    std::string& why) {
    auto* eng = hostEngine();
    LayoutNode* node = layoutNodeOf(container);
    if (!eng || !eng->textMetrics() || !node) {
        why = "no layout";
        return false;
    }
    const double fontPx = std::max(1.0, parsePx(compStyle(container, "font-size"), 16.0));
    const float rem = rootFontPx(container);
    const auto at = [&](double F, double (&out)[2]) {
        ScaledNode scaled(node, node->parent(), Scale{F, false, why, text});
        out[0] = out[1] = std::numeric_limits<double>::quiet_NaN();
        if (scaled.children().empty()) return;
        LayoutNode* item = scaled.children().front();
        float widest = 0.0f;
        htmlayout::layout::setRootFontSize(static_cast<float>(rem * F));
        if (htmlayout::layout::measureTextItem(&scaled, item, static_cast<float>(fontPx * F), *eng->textMetrics(), &widest)) {
            out[0] = widest;
            out[1] = item->box.contentRect.width;
        }
        htmlayout::layout::setRootFontSize(rem);
    };
    double live[2];
    at(1.0, live);
    // (At 1 alone nothing is asked of how it scales.)
    if (cfg.fontScaleMin == 1.0 && cfg.fontScaleMax == 1.0) why.clear();
    if (!std::isfinite(live[0]) || !std::isfinite(live[1])) {
        why = "no text width";
        return false;
    }
    return why.empty() && linearWidths(cfg, live, at, word, line, why);
}

}  // namespace bro::bronze_host::verify_layout_detail
