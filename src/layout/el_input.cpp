#include "layout/el_input.h"
#include "dom/control_state.h"
#include "dom/element.h"
#include "dom/element_geometry.h"
#include "render/renderer.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>

namespace bro::layout {

ElInput::ElInput(render::Renderer* renderer)
    : renderer_(renderer) {}

std::string ElInput::getAttr(const std::string& name) const {
    return elem_ ? elem_->getAttribute(name) : "";
}

ElInput::InputType ElInput::inputType(dom::Element* el) const {
    auto* e = el ? el : elem_;
    if (!e) return InputType::Text;
    using dom::InputKind;
    switch (dom::inputKindOf(e)) {
        case InputKind::Password: return InputType::Password;
        case InputKind::Button:   return InputType::Button;
        case InputKind::Submit:   return InputType::Submit;
        case InputKind::Reset:    return InputType::Reset;
        case InputKind::Checkbox: return InputType::Checkbox;
        case InputKind::Radio:    return InputType::Radio;
        case InputKind::Range:    return InputType::Range;
        case InputKind::Number:   return InputType::Number;
        case InputKind::Color:    return InputType::Color;
        case InputKind::Hidden:   return InputType::Hidden;
        case InputKind::Email:    return InputType::Email;
        case InputKind::Tel:      return InputType::Tel;
        case InputKind::Url:      return InputType::Url;
        case InputKind::Search:   return InputType::Search;
        case InputKind::Image:    return InputType::Image;
        default:                  return InputType::Text;
    }
}

bool ElInput::isTextType(dom::Element* el) const {
    auto t = inputType(el);
    return t == InputType::Text || t == InputType::Password ||
           t == InputType::Email || t == InputType::Tel ||
           t == InputType::Url || t == InputType::Search ||
           t == InputType::Number;
}

bool ElInput::isButtonType(dom::Element* el) const {
    auto t = inputType(el);
    return t == InputType::Button || t == InputType::Submit || t == InputType::Reset || t == InputType::Image;
}

float ElInput::rangeMin() const {
    std::string a = getAttr("min");
    return a.empty() ? 0.0f : static_cast<float>(atof(a.c_str()));
}

float ElInput::rangeMax() const {
    std::string a = getAttr("max");
    return a.empty() ? 100.0f : static_cast<float>(atof(a.c_str()));
}

float ElInput::rangeStep() const {
    std::string a = getAttr("step");
    float v = a.empty() ? 0.0f : static_cast<float>(atof(a.c_str()));
    return v > 0 ? v : 1.0f;
}

float ElInput::rangeValue() const {
    return static_cast<float>(atof(dom::liveValue(elem_).c_str()));
}

void ElInput::setRangeValue(float v) {
    float mn = rangeMin(), mx = rangeMax(), st = rangeStep();
    v = std::clamp(v, mn, mx);
    if (st > 0) {
        v = mn + std::round((v - mn) / st) * st;
        v = std::clamp(v, mn, mx);
    }
    if (elem_) {
        char buf[64];
        std::snprintf(buf, sizeof(buf), "%g", static_cast<double>(v));
        dom::setEditText(elem_, buf);
    }
}

void ElInput::getContentSize(float& w, float& h, float maxWidth) {
    auto t = inputType(nullptr);
    if (t == InputType::Hidden) { w = 0; h = 0; return; }
    if (t == InputType::Image && elem_->imageNaturalWidth() > 0 && elem_->imageNaturalHeight() > 0) {
        w = static_cast<float>(elem_->imageNaturalWidth());
        h = static_cast<float>(elem_->imageNaturalHeight());
        return;
    }

    // Read dimensions from computed style (set by UA stylesheet)
    if (elem_) {
        auto& style = elem_->computedStyle();
        auto wIt = style.find("width");
        auto hIt = style.find("height");
        auto parseFixedPx = [](const std::string& s, float& out) {
            if (s.empty() || s == "auto") return;
            char* end = nullptr;
            float v = std::strtof(s.c_str(), &end);
            if (end == s.c_str() || v <= 0) return;
            while (*end == ' ' || *end == '\t') ++end;
            if (*end == '\0' || std::string_view(end) == "px") out = v;
        };
        if (wIt != style.end()) parseFixedPx(wIt->second, w);
        if (hIt != style.end()) parseFixedPx(hIt->second, h);
        if (w > 0 && h > 0) return;
    }

    // Fallback defaults if style didn't provide dimensions
    if (t == InputType::Checkbox || t == InputType::Radio) { w = 13; h = 13; return; }
    if (t == InputType::Range) { w = 160; h = 20; return; }
    if (t == InputType::Color) { w = 44; h = 24; return; }
    if (isButtonType(nullptr)) {
        // Button-type inputs (submit/reset/button) shrink to fit their label
        // just like <button> — content width = label text width, content
        // height = one line. The UA button box model (padding 1px 6px,
        // 2px border, border-box) then wraps it, matching Chromium exactly.
        float labelW = 0.f;
        float lineH = 16.0f;
        if (elem_ && renderer_) {
            auto fr = getFontRef();
            std::string val = displayText_();
            if (!val.empty()) labelW = renderer_->measureText(val, fr).width;
            auto lm = render::LineMetrics::from(renderer_->measureText("M", fr));
            if (lm.lineHeight() > 0) lineH = lm.lineHeight();
        }
        w = labelW;
        h = lineH;
        return;
    }

    // Text-like inputs: width derives from the `size` attribute (default 20)
    // times the font's average lowercase advance, plus a fixed decoration
    // allowance — matching Chromium's default text-field metrics (size=20 at
    // 16px sans → 195px content; at 13.333px → 169px). Height is one line.
    int sizeAttr = 20;
    {
        std::string s = getAttr("size");
        if (!s.empty()) { int v = atoi(s.c_str()); if (v > 0) sizeAttr = v; }
    }
    float charW = 8.9f;
    float lineH = 16.0f;
    if (renderer_) {
        auto fr = getFontRef();
        float zeroW = renderer_->measureText("0", fr).width;
        if (zeroW > 0) charW = zeroW;
        auto lm = render::LineMetrics::from(renderer_->measureText("M", fr));
        float lh = std::round(lm.ascent) + std::round(lm.descent) + std::round(lm.leading);
        if (lh > 0) lineH = lh;
    }
    if (fitsContent(elem_)) {
        std::string shown = displayText_();
        if (shown.empty()) shown = getAttr("placeholder");
        w = 1.0f;   // the caret
        if (renderer_ && !shown.empty()) w += std::ceil(renderer_->measureText(shown, getFontRef()).width);
        switch (dom::inputKindOf(elem_)) {
            case dom::InputKind::Number: w += kSpinButtonWidth; break;
            case dom::InputKind::Date: case dom::InputKind::Month: case dom::InputKind::Week:
            case dom::InputKind::Time: case dom::InputKind::LocalDateTime: w += kPickerButtonWidth; break;
            default: break;
        }
        h = lineH;
        return;
    }
    w = std::round(sizeAttr * charW + 29.0f);
    // Don't overflow a narrow containing box (preserves the prior clamp for
    // inputs placed in tight columns).
    if (maxWidth > 0 && maxWidth < 200 && maxWidth < w) w = maxWidth;
    h = lineH;
}

render::FontRef ElInput::getFontRef() const {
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
        if (end != sit->second.c_str() && v >= 0) size = v;
    }

    return render::FontRef{family, size, 400, false};
}

std::string ElInput::displayText_() const {
    // An image button says its `alt` when it has no picture and none is coming.
    if (inputType(nullptr) == InputType::Image)
        return !elem_->imageOk() && (elem_->imageComplete() || getAttr("src").empty()) ? getAttr("alt") : std::string();
    std::string val = dom::editText(elem_);
    if (inputType(nullptr) == InputType::Password) {
        size_t codepoints = 0;
        for (unsigned char c : val) {
            if ((c & 0xC0u) != 0x80u) ++codepoints;
        }
        return std::string(codepoints, '*');
    }
    // A submit or reset button without a value says what it does.
    if (elem_ && !elem_->hasAttribute("value")) {
        if (inputType(nullptr) == InputType::Submit) return "Submit";
        if (inputType(nullptr) == InputType::Reset) return "Reset";
    }
    return val;
}

ElInput::DrawPos ElInput::contentBox_() const {
    if (!elem_) return {0, 0, 0, 0};
    auto r = dom::absoluteContentBox(elem_);
    return {r.x + docOffsetX_, r.y + docOffsetY_, r.width, r.height};
}

} // namespace bro::layout
