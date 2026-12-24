#include "layout/el_select.h"
#include "layout/draw_traversal.h"
#include "dom/element.h"
#include "dom/element_geometry.h"
#include "dom/text_node.h"
#include "dom/node.h"
#include "render/renderer.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace bro::layout {

using bromath::cfromColor8;

ElSelect::ElSelect(render::Renderer* renderer)
    : renderer_(renderer) {}

std::vector<ElSelect::Option> ElSelect::getOptions() const {
    std::vector<Option> opts;
    if (!elem_) return opts;

    auto collect = [&](auto&& self, dom::Element* parent) -> void {
        for (auto* child : parent->children()) {
            const std::string& tag = child->tagName();
            if (tag == "OPTGROUP" || tag == "optgroup") {
                self(self, child);
                continue;
            }
            if (tag != "OPTION" && tag != "option") continue;

            Option opt;
            opt.value = child->getAttribute("value");

            std::string text = child->textContent();
            while (!text.empty() && (text.front() == ' ' || text.front() == '\n' || text.front() == '\t'))
                text.erase(text.begin());
            while (!text.empty() && (text.back() == ' ' || text.back() == '\n' || text.back() == '\t'))
                text.pop_back();
            opt.text = text;

            if (!child->hasAttribute("value")) opt.value = opt.text;

            {
                const auto& style = child->computedStyle();
                auto tt = style.find("text-transform");
                if (tt != style.end() && !tt->second.empty())
                    opt.text = DrawTraversal::applyTextTransform(opt.text, tt->second);
            }
            opts.push_back(std::move(opt));
        }
    };
    collect(collect, elem_);
    return opts;
}

void ElSelect::initSelectedIndex() {
    if (!elem_) return;
    if (elem_->hasPendingSelectedIndex()) {
        selectedIndex_ = elem_->pendingSelectedIndex();
        return;
    }
    int idx = 0;
    auto findSel = [&](auto&& self, dom::Element* parent) -> bool {
        for (auto* child : parent->children()) {
            const std::string& tag = child->tagName();
            if (tag == "OPTGROUP" || tag == "optgroup") {
                if (self(self, child)) return true;
                continue;
            }
            if (tag != "OPTION" && tag != "option") continue;
            if (child->hasAttribute("selected")) {
                selectedIndex_ = idx;
                return true;
            }
            ++idx;
        }
        return false;
    };
    findSel(findSel, elem_);
}

render::FontRef ElSelect::getFontRef() const {
    if (!elem_) return {std::string_view{"Arial"}, 16.0f, 400, false};
    auto& style = elem_->computedStyle();
    std::string_view family = "Arial";
    auto it = style.find("font-family");
    if (it != style.end() && !it->second.empty()) family = it->second;
    float size = 16.0f;
    auto sit = style.find("font-size");
    if (sit != style.end()) {
        char* end = nullptr;
        float v = std::strtof(sit->second.c_str(), &end);
        if (end != sit->second.c_str() && v > 0) size = v;
    }
    return render::FontRef{family, size, 400, false};
}

void ElSelect::getContentSize(float& w, float& h) {
    if (!renderer_) {
        w = 120;
        h = 20;
        return;
    }
    render::FontRef fontRef = getFontRef();
    auto lm = render::LineMetrics::from(renderer_->measureText("M", fontRef));

    auto opts = getOptions();
    float maxW = 0.0f;
    for (auto& opt : opts) {
        if (!opt.text.empty()) {
            auto tm = renderer_->measureText(opt.text, fontRef);
            maxW = std::max(maxW, tm.width);
        }
    }
    w = std::ceil(maxW) + 20.0f; // widest option label + dropdown-arrow area
    // Closed-select content height: one "normal" line box (per-component
    // rounded ascent+descent+leading, as Blink/htmlayout compute it) plus the
    // 1px the browser reserves for the control's inner frame — border-box then
    // adds the 1px border each side → 21px at 16px sans, matching Chromium.
    h = std::round(lm.ascent) + std::round(lm.descent) + std::round(lm.leading) + 1.0f;
}

ElSelect::DrawPos ElSelect::lastDrawPos() const {
    if (!elem_) return lastDrawPos_;
    auto r = dom::absoluteBorderBox(elem_);
    return {r.x + docOffsetX_, r.y + docOffsetY_, r.width, r.height};
}

void ElSelect::draw(render::Renderer* renderer,
                    const htmlayout::layout::LayoutBox& box,
                    const htmlayout::css::ComputedStyle& /*style*/,
                    float offsetX, float offsetY,
                    float docOffsetX, float docOffsetY) {
    if (!renderer || !elem_) return;

    struct RendererGuard { render::Renderer*& slot; render::Renderer* prev; ~RendererGuard() { if (prev) slot = prev; } } rguard{renderer_, renderer_};
    renderer_ = renderer;

    float x = box.contentRect.x + offsetX;
    float y = box.contentRect.y + offsetY;
    float w = box.contentRect.width;
    float h = box.contentRect.height;

    if (w <= 0 || h <= 0) return;

    // Store the border-box position for dropdown placement and hit testing.
    // This matches getBoundingClientRect and ensures the dropdown aligns with
    // the visible element bounds (including padding/border). Must go through
    // the ancestor-transform-projected rect (same fix as canvas/webgl/scene
    // layers and the range-slider), or a select under a zoomed/panned
    // ancestor opens its dropdown at the raw pre-transform layout position.
    // absoluteBorderBox() is document-space; the caller's doc→surface offset
    // (just −scroll for the app document) lands this in the pass's surface
    // space — app content space, where App overlays anchor and receive input.
    docOffsetX_ = docOffsetX;
    docOffsetY_ = docOffsetY;
    auto screenRect = dom::absoluteBorderBox(elem_);
    lastDrawPos_ = {screenRect.x + docOffsetX, screenRect.y + docOffsetY,
                    screenRect.width, screenRect.height};

    render::FontRef fontRef = getFontRef();
    auto lm = render::LineMetrics::from(renderer_->measureText("M", fontRef));

    // Respect CSS `color` for selected-option text and the dropdown arrow,
    // so dark themes can read the selection. Falls back to black if unset.
    bromath::Color color = cfromColor8({0, 0, 0, 255});
    if (elem_) {
        auto& style = elem_->computedStyle();
        auto cIt = style.find("color");
        if (cIt != style.end() && !cIt->second.empty()) {
            bromath::Color parsed;
            if (DrawTraversal::tryParseColor(cIt->second, parsed)) {
                color = parsed;
            }
        }
    }
    float textY = lm.baselineY(y, h);

    renderer_->save();
    renderer_->setClip(x, y, w, h);

    auto opts = getOptions();
    int idx = std::clamp(selectedIndex_, 0, std::max(0, static_cast<int>(opts.size()) - 1));
    if (!opts.empty() && idx < static_cast<int>(opts.size())) {
        // The label stops short of the arrow, cut with an ellipsis where it
        // does not fit (as Chromium draws it). Clipped only to the box, a long
        // value ran under the arrow and the two read as one smudge.
        const float room = w - 20.0f;
        std::string label = opts[idx].text;
        if (room > 0 && renderer_->measureText(label, fontRef).width > room) {
            static const std::string kEllipsis = "\xE2\x80\xA6";
            const float ew = renderer_->measureText(kEllipsis, fontRef).width;
            while (!label.empty() &&
                   renderer_->measureText(label, fontRef).width + ew > room) {
                // Drop one UTF-8 code point from the end.
                size_t n = label.size() - 1;
                while (n > 0 && (static_cast<unsigned char>(label[n]) & 0xC0) == 0x80) --n;
                label.resize(n);
            }
            while (!label.empty() && label.back() == ' ') label.pop_back();
            label += kEllipsis;
        }
        renderer_->drawText(label, x, textY, fontRef, color);
    }

    // Dropdown arrow, which appearance: none leaves to the page
    const auto look = elem_ ? elem_->computedStyle().find("appearance") : htmlayout::css::ComputedStyle::const_iterator{};
    if (elem_ && (look == elem_->computedStyle().end() || look->second == "none")) {
        renderer_->restore();
        return;
    }
    float arrowX = x + w - 16.0f;
    float arrowY = y + h / 2.0f;
    render::PointF arrowPts[3] = {
        {arrowX, arrowY - 3.0f},
        {arrowX + 8.0f, arrowY - 3.0f},
        {arrowX + 4.0f, arrowY + 3.0f}
    };
    renderer_->drawPolygon(std::span<const render::PointF>(arrowPts, 3),
                          color, cfromColor8({0, 0, 0, 0}), 0.0f);

    renderer_->restore();
}

} // namespace bro::layout
