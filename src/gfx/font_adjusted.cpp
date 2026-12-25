#include "gfx/font_adjusted.h"

#include <algorithm>
#include <iterator>

namespace bro::gfx {

namespace {

class ChangedFace final : public Face {
public:
    ChangedFace(FaceRef face, FaceChanges how) : face_(std::move(face)), how_(std::move(how)) {
        family_ = face_->family();
        style_ = how_.style.value_or(face_->style());
        unitsPerEm_ = face_->unitsPerEm();
        sizeAdjust_ = face_->sizeAdjust() * how_.size;
        features_ = how_.features.empty() ? face_->features() : how_.features;
        palette_ = how_.palette.plain() ? face_->palette() : how_.palette;
    }

    uint16_t glyph(char32_t c) const override {
        if (!how_.characters.empty()) {
            const auto after = std::upper_bound(how_.characters.begin(), how_.characters.end(), c,
                                                [](char32_t v, const auto& r) { return v < r.first; });
            if (after == how_.characters.begin() || c > std::prev(after)->second) return 0;
        }
        return face_->glyph(how_.as ? how_.as(c) : c);
    }

    FontMetrics metrics(float size, Hint hint) const override {
        FontMetrics m = face_->metrics(size, hint);
        if (how_.ascent >= 0) m.ascent = -size * how_.ascent;
        if (how_.descent >= 0) m.descent = size * how_.descent;
        if (how_.lineGap >= 0) m.leading = size * how_.lineGap;
        return m;
    }

    std::vector<uint8_t> table(uint32_t tag) const override { return face_->table(tag); }
    std::vector<std::pair<uint32_t, float>> axes() const override { return face_->axes(); }
    FaceRef varied(std::span<const std::pair<uint32_t, float>> at) const override { return changed(face_->varied(at), how_); }
    FaceRef unmade(bool boldness, bool slant) const override { return changed(face_->unmade(boldness, slant), how_); }
    float advance(uint16_t g, float size, Hint hint) const override { return face_->advance(g, size, hint); }
    Path outline(uint16_t g, float size, Hint hint) const override { return face_->outline(g, size, hint); }
    bool mask(uint16_t g, float size, const Matrix& m, Point origin, Hint hint, GlyphMask& out) const override {
        return face_->mask(g, size, m, origin, hint, out);
    }
    bool widerMask(uint16_t g, float size, float wider, const Matrix& m, Point origin, Hint hint, GlyphMask& out) const override {
        return face_->widerMask(g, size, wider, m, origin, hint, out);
    }
    bool drawsColor(uint16_t g) const override { return face_->drawsColor(g); }

private:
    const FaceRef face_;
    const FaceChanges how_;
};

} // namespace

FaceRef changed(FaceRef face, FaceChanges how) {
    if (!face || how.none()) return face;
    return std::make_shared<ChangedFace>(std::move(face), std::move(how));
}

} // namespace bro::gfx
