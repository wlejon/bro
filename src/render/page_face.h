#pragma once

// A font file as an @font-face rule or a script's FontFace describes it: its
// characters and metrics, and the designs a variable font stands at.

#include "gfx/font.h"
#include "gfx/font_adjusted.h"

#include "css/font_design.h"
#include "css/font_face.h"

#include <memory>
#include <mutex>
#include <vector>

namespace bro::render {

class PageFace {
public:
    PageFace(gfx::FaceRef file, const htmlayout::css::FontFaceDescriptors& says);

    /// The face for text of a style: a variable font's at its weight and width,
    /// as far as the rule's ranges go, and drawn for text of `opticalSize` px (0:
    /// as it is). The same one each time, as long as few are asked for. Any thread.
    gfx::FaceRef at(const gfx::FontStyle& style, float opticalSize = 0) const;
    /// Whether it is for a character, and the file has it.
    bool has(char32_t c) const;

private:
    // Whether text moves the axis: the file has it and the rule's
    // font-variation-settings do not say where to stand.
    bool follows(const std::vector<std::pair<uint32_t, float>>& has, uint32_t tag) const;

    const gfx::FaceRef file_;
    gfx::FaceChanges changes_;
    htmlayout::css::FontAxes axes_;   // font-variation-settings
    int weight_, weightMax_;
    float stretch_, stretchMax_;
    bool italic_;
    bool byWeight_ = false, byWidth_ = false, bySize_ = false;
    struct Made {
        int weight;
        float stretch, size;
        gfx::FaceRef face;
    };
    mutable std::mutex mutex_;
    mutable std::vector<Made> made_;
};
using PageFaceRef = std::shared_ptr<const PageFace>;

} // namespace bro::render
