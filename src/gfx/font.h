#pragma once

// Fonts: the faces installed or loaded from a file, and what one of them looks
// like at a size. The system draws the glyphs, so text looks as it does
// elsewhere on the machine; font_<system>.cpp is all that differs between them.

#include "gfx/canvas.h"

#include <atomic>
#include <memory>
#include <mutex>
#include <span>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace bro_hb { struct hb_face_t; }
using bro_hb::hb_face_t;

namespace bro::gfx {

struct FontStyle {
    int weight = 400;
    bool italic = false;
    float stretch = 100;   // how wide, in percent of a normal face
    bool operator==(const FontStyle&) const = default;
};

/// Distances from the baseline, y down: the ascent is negative.
struct FontMetrics {
    float ascent = 0, descent = 0, leading = 0;
    float top = 0, bottom = 0;      // of every glyph
    float xHeight = 0, capHeight = 0;
    float underline = 0, underlineThickness = 0;
    float strikeout = 0, strikeoutThickness = 0;
};

/// How far outlines are moved to sit on whole pixels. None also leaves
/// baselines where they fall.
enum class Hint : uint8_t { None, Slight, Full };

/// The colours the glyphs of a face with colours of its own are drawn in.
struct Palette {
    static constexpr int kLight = -1, kDark = -2;   // its first for a background like that
    int base = 0;                                   // of those in the font, or one of these
    std::vector<std::pair<uint32_t, Color>> colors; // in place of the font's
    bool plain() const { return base == 0 && colors.empty(); }
};

/// One face of a family. Everything here may be called from any thread.
class Face {
public:
    Face();
    virtual ~Face();
    Face(const Face&) = delete;

    uint32_t id() const { return id_; }                    // no other face ever has it
    const std::string& family() const { return family_; }
    FontStyle style() const { return style_; }
    int unitsPerEm() const { return unitsPerEm_; }
    /// What the size text is set in is multiplied by to set it in this face
    /// (render/font_family.h does), and the OpenType features it is shaped with
    /// unless the text asks otherwise: a page's face has them (font_adjusted.h).
    float sizeAdjust() const { return sizeAdjust_; }
    const std::string& features() const { return features_; }
    const Palette& palette() const { return palette_; }

    /// 0 when it has none.
    virtual uint16_t glyph(char32_t c) const = 0;
    virtual std::vector<uint8_t> table(uint32_t tag) const = 0;
    /// A variable font's axes and where this face is on them.
    virtual std::vector<std::pair<uint32_t, float>> axes() const { return {}; }
    /// A variable font's file at other places on some of its axes, each as far
    /// as the axis goes. Null for any other face.
    virtual std::shared_ptr<const Face> varied(std::span<const std::pair<uint32_t, float>>) const { return nullptr; }

    /// The face without the boldness, or the slant, that the system made for a
    /// family that has none. Null when nothing of it is made.
    virtual std::shared_ptr<const Face> unmade(bool /*boldness*/, bool /*slant*/) const { return nullptr; }

    virtual FontMetrics metrics(float size, Hint hint) const = 0;
    virtual float advance(uint16_t glyph, float size, Hint hint) const = 0;
    virtual Path outline(uint16_t glyph, float size, Hint hint) const = 0;
    /// Drawn by the system with its origin at `origin`, which is within a pixel
    /// of (0, 0), and mapped by the matrix's a..d. False when it cannot be, and
    /// is to be drawn from its outline. The coverage is as it comes, without
    /// contrast or gamma.
    virtual bool mask(uint16_t glyph, float size, const Matrix& m, Point origin, Hint hint, GlyphMask& out) const = 0;

    /// The same with its outline drawn `wider` (at `size`), where the system
    /// draws text heavier than its outline and bolder() would not show. False
    /// where it does not.
    virtual bool widerMask(uint16_t, float /*size*/, float /*wider*/, const Matrix&, Point /*origin*/, Hint, GlyphMask&) const {
        return false;
    }

    /// Whether mask() gives this glyph in its own colours, and not its coverage.
    virtual bool drawsColor(uint16_t) const { return false; }

    /// Whether some glyphs have colours of their own.
    bool colored() const;
    hb_face_t* harfbuzz() const;

protected:
    std::string family_;
    FontStyle style_;
    int unitsPerEm_ = 1000;
    float sizeAdjust_ = 1;
    std::string features_;
    Palette palette_;

private:
    const uint32_t id_;
    mutable std::once_flag once_;
    mutable hb_face_t* hb_ = nullptr;
    mutable bool colored_ = false;
};
using FaceRef = std::shared_ptr<const Face>;

/// The installed fonts. Null when there is none that fits.
FaceRef matchFamily(const std::string& family, FontStyle style);
FaceRef matchDefault(FontStyle style);
/// One that has `c`, as like `family` as can be. `language` (BCP 47: "ja",
/// "zh-Hant") tells whose form of an ideograph is meant; empty is the user's.
FaceRef matchCharacter(const std::string& family, FontStyle style, char32_t c, const std::string& language = {});
/// A font file's bytes: TrueType, OpenType.
FaceRef loadFace(std::shared_ptr<const void> keep, const void* data, size_t size);
/// The same, or one packed as WOFF or WOFF2 (woff.h).
FaceRef loadFontFile(std::shared_ptr<const void> keep, const void* data, size_t size);
std::vector<std::string> fontFamilies();

/// Faces to look for a character in before the system is asked for one.
class MoreFaces {
public:
    virtual ~MoreFaces() = default;
    /// Null when none has it.
    virtual FaceRef faceWith(char32_t c) const = 0;
    /// One that draws a character even where the font's own face has it, or null.
    virtual FaceRef faceBefore(char32_t) const { return nullptr; }
};
#ifdef __APPLE__
/// Whether CoreGraphics draws glyphs smoothed, which is a setting of the user's.
bool systemSmoothsGlyphs();
#endif

/// A glyph's outline at a size, made bolder: for faces that are not bold where one was asked for.
Path bolder(const Path& p, float size);

/// A face at a size.
struct Font {
    FaceRef face;
    float size = 16;
    float scaleX = 1, skewX = 0;   // x' = scaleX x + skewX y
    bool bold = false;             // made bolder than the face is
    Hint hint = Hint::Slight;
    std::shared_ptr<const MoreFaces> more = nullptr;   // the rest of what a page asked for
    std::string language = {};     // of what is written in it: its BCP 47 tag
    bool mayEmbolden = true, mayLean = true;   // a face that stands in for this one, and is not bold or italic

    static constexpr float kLargestMask = 256;   // beyond it glyphs are drawn as paths
    /// What leans, or is so large, is not moved onto whole pixels.
    Hint fitted() const { return skewX != 0 || size > kLargestMask ? Hint::None : hint; }
    FontMetrics metrics() const { return face ? face->metrics(size, fitted()) : FontMetrics{}; }
    uint16_t glyph(char32_t c) const { return face ? face->glyph(c) : uint16_t(0); }
    float advance(uint16_t glyph) const { return face ? face->advance(glyph, size, fitted()) * scaleX : 0; }
    Path outline(uint16_t glyph) const;
    /// Where it leaves a mark, colours included.
    Rect inkBounds(uint16_t glyph) const;
};

/// The masks of a font's glyphs for one transform and colour, made as they are
/// asked for and shared by every canvas. Those used least recently go first.
class Strike {
public:
    static std::shared_ptr<Strike> find(const Font& font, const Matrix& toPixels, const Paint& paint);

    /// The glyph with its origin at `at` in the target's pixels; its mask is
    /// null when it is blank. It lives as long as the strike.
    DisplayList::Glyph glyph(uint16_t glyph, Point at);

    struct Key;
    explicit Strike(const Key& key);
    ~Strike();
    size_t bytes() const { return bytes_.load(std::memory_order_relaxed); }

private:
    std::unique_ptr<GlyphMask> make(uint16_t glyph, Point origin) const;

    std::unique_ptr<Key> key_;
    float size_ = 0;       // what the system is asked for, and what is left to map
    Matrix rest_;
    bool stepX_ = true, stepY_ = false;   // which way origins may lie between pixels
    std::mutex mutex_;
    std::unordered_map<uint32_t, std::unique_ptr<GlyphMask>> masks_;
    std::atomic<size_t> bytes_{0};
};

/// Glyphs with their origins at `at` in the canvas's space.
void drawGlyphs(Canvas& canvas, const Font& font, std::span<const uint16_t> glyphs, std::span<const Point> at,
                const Paint& paint);

/// What the layers of a glyph with colours of its own are drawn on. Every save,
/// clip and group has its restore or endGroup.
class GlyphLayers {
public:
    virtual ~GlyphLayers() = default;
    virtual void save() = 0;
    virtual void restore() = 0;
    virtual void concat(const Matrix& m) = 0;
    virtual void clipPath(const Path& p) = 0;
    virtual void clipRect(const Rect& r) = 0;
    /// All that the clip leaves.
    virtual void fill(const Paint& p) = 0;
    virtual void drawImage(const ImageRef& image, const Rect& dst) = 0;
    virtual void beginGroup() = 0;
    virtual void endGroup(Blend b) = 0;
};
/// The glyph's layers, its origin at (0, 0); `pixels` to an em picks among
/// embedded pictures. False when it has none, or is the system's to draw.
bool drawGlyphLayers(GlyphLayers& to, const Font& font, uint16_t glyph, const Color& text, float pixels);

/// A glyph with colours of its own, its origin at (0, 0). False when it has none.
bool drawColorGlyph(Canvas& canvas, const Font& font, uint16_t glyph, const Color& text);

} // namespace bro::gfx
