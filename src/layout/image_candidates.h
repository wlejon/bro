#pragma once

// Which picture an <img> shows: HTML's source sets (srcset, sizes, <picture>
// and its <source> elements) and the choice from one by the screen's density.

#include <string>
#include <string_view>
#include <vector>

namespace bro::dom { class Element; }
namespace htmlayout::css { struct MediaContext; }

namespace bro::layout {

struct ImageCandidate {
    std::string url;
    double density = 1.0;   // of `x`; of `width` once the size is known
    int width = 0;          // of `w`; 0 without one
};

// A srcset attribute's candidates; the ones that are not right are left out.
std::vector<ImageCandidate> parseSrcset(std::string_view srcset);

// The width in CSS px a sizes attribute comes to. `autoWidth` is what `auto`
// says, below 0 where `auto` is not allowed.
double evaluateSizes(std::string_view sizes, const htmlayout::css::MediaContext& media, double autoWidth);

struct ImageSelection {
    std::string url;        // empty: nothing to show
    double density = 1.0;
    bool fromSet = false;   // srcset or <picture> had a say: it may change with the viewport
    bool sized = false;     // of a <source> with a width or height attribute
    float width = -1.0f;
    float height = -1.0f;
};

ImageSelection selectImage(const dom::Element* img);

// loading=lazy.
bool isLazyImage(const dom::Element* img);

}  // namespace bro::layout
