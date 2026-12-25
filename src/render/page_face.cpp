#include "render/page_face.h"

#include "css/font_features.h"
#include "css/font_variants.h"

#include <algorithm>
#include <utility>

namespace bro::render {

namespace {

constexpr uint32_t kWeight = 0x77676874, kWidth = 0x77647468, kOpticalSize = 0x6F70737A;   // wght, wdth, opsz

constexpr std::size_t kMostDesigns = 64;

} // namespace

PageFace::PageFace(gfx::FaceRef file, const htmlayout::css::FontFaceDescriptors& says)
    : file_(std::move(file)),
      weight_(says.weight),
      weightMax_(std::max(says.weight, says.weightMax)),
      stretch_(says.stretch),
      stretchMax_(std::max(says.stretch, says.stretchMax)),
      italic_(says.italic) {
    if (!says.variationSettings.empty()) htmlayout::css::parseFontVariations(says.variationSettings, axes_);
    for (const auto& r : says.unicodeRange)
        changes_.characters.emplace_back(static_cast<char32_t>(r.first), static_cast<char32_t>(r.last));
    changes_.size = std::max(says.sizeAdjust, 1e-3f);   // (never none: other faces' sizes are had from it)
    changes_.ascent = says.ascentOverride;
    changes_.descent = says.descentOverride;
    changes_.lineGap = says.lineGapOverride;
    if (!says.featureSettings.empty())
        changes_.features = htmlayout::css::resolveFontFeatures(htmlayout::css::FontVariants{}, says.featureSettings);
    if (file_) {
        const auto has = file_->axes();
        byWeight_ = follows(has, kWeight);
        byWidth_ = follows(has, kWidth);
        bySize_ = follows(has, kOpticalSize);
    }
}

bool PageFace::follows(const std::vector<std::pair<uint32_t, float>>& has, uint32_t tag) const {
    const auto is = [tag](const auto& axis) { return axis.first == tag; };
    return std::any_of(has.begin(), has.end(), is) && std::none_of(axes_.begin(), axes_.end(), is);
}

bool PageFace::has(char32_t c) const {
    if (!file_) return false;
    const auto& ranges = changes_.characters;
    const auto in = [c](const auto& r) { return c >= r.first && c <= r.second; };
    return (ranges.empty() || std::any_of(ranges.begin(), ranges.end(), in)) && file_->glyph(c) != 0;
}

gfx::FaceRef PageFace::at(const gfx::FontStyle& style, float opticalSize) const {
    if (!file_) return nullptr;
    const int weight = byWeight_ ? std::clamp(style.weight, weight_, weightMax_) : 0;
    const float stretch = byWidth_ ? std::clamp(style.stretch, stretch_, stretchMax_) : 0;
    const float size = bySize_ ? opticalSize : 0;
    std::lock_guard lock(mutex_);
    for (const Made& m : made_)
        if (m.weight == weight && m.stretch == stretch && m.size == size) return m.face;
    htmlayout::css::FontAxes axes = axes_;
    if (byWeight_) axes.emplace_back(kWeight, static_cast<float>(weight));
    if (byWidth_) axes.emplace_back(kWidth, stretch);
    if (size > 0) axes.emplace_back(kOpticalSize, size);
    gfx::FaceRef face = axes.empty() ? nullptr : file_->varied(axes);
    if (made_.size() >= kMostDesigns) made_.erase(made_.begin());
    // It counts as what the rule says it is.
    gfx::FaceChanges changes = changes_;
    changes.style = gfx::FontStyle{byWeight_ ? weight : weightMax_, italic_, byWidth_ ? stretch : stretch_};
    made_.push_back({weight, stretch, size, gfx::changed(face ? std::move(face) : file_, std::move(changes))});
    return made_.back().face;
}

} // namespace bro::render
