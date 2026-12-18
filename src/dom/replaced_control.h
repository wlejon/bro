#pragma once

#include <cstdint>
#include <string>

namespace bro::dom {

enum class ControlKind : uint8_t {
    None = 0,
    Input,
    Textarea,
    Select,
    Svg,
    Video,
    Terminal,
    RemoteView,
};

// Abstract base for replaced-element controllers implemented in bro::layout.
// Keeps src/dom/ free of concrete layout/el_*.h headers while preserving a
// single owned control slot per Element.
class ReplacedControl {
public:
    virtual ~ReplacedControl() = default;
    virtual ControlKind kind() const = 0;

    virtual void intrinsicSize(float& w, float& h, float maxWidth) = 0;

    // Optional scrolling hooks (ElInput scrolls X, ElTextarea scrolls Y).
    virtual float contentScrollHeight() const { return 0.0f; }
    virtual float contentScrollWidth() const { return 0.0f; }
    virtual bool hasCustomHorizontalScroll() const { return false; }
    virtual void setScrollY(float /*y*/) {}
    virtual void setScrollX(float /*x*/) {}

    // Optional attribute hook (ElVideo reloads on src change).
    virtual void onSrcAttributeChanged(const std::string& /*val*/) {}
};

} // namespace bro::dom
