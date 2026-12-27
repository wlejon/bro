// Fonts on Linux: FreeType draws the glyphs, fontconfig says which there are.

#include "gfx/font.h"

#include <fontconfig/fontconfig.h>
#include <ft2build.h>
#include FT_FREETYPE_H
#include FT_ADVANCES_H
#include FT_MULTIPLE_MASTERS_H
#include FT_OUTLINE_H
#include FT_SIZES_H
#include FT_TRUETYPE_TABLES_H

#include <algorithm>
#include <cstring>

namespace bro::gfx {

namespace {

struct System {
    FT_Library library = nullptr;
    std::mutex mutex;   // held to open and to close a face; what is done with one has the face's own
    FcConfig* config = nullptr;
    struct Made {
        std::string file;
        int index;
        bool bold;
        Matrix lean;
        FontStyle style;
        FaceRef face;
    };
    std::mutex facesMutex;
    std::vector<Made> faces;   // one Face for each that was matched
    // What matchFamily answered. The fonts are those there were at the start
    // (config is read once), so an answer stays right, "none" too.
    struct Answer {
        std::string family;
        FontStyle style;
        FaceRef face;
    };
    std::mutex answersMutex;
    std::vector<Answer> answers;
};
System& sys() {
    static System* s = [] {
        auto* made = new System;   // fonts are used until the process ends
        if (FT_Init_FreeType(&made->library)) made->library = nullptr;
        made->config = FcInitLoadConfigAndFonts();
        return made;
    }();
    return *s;
}

// In 26.6. (The little more is for a size that came out of a division, just short of what it was.)
FT_F26Dot6 dot6(float v) { return std::max<FT_F26Dot6>(1, FT_F26Dot6(std::min(v, 16384.0f) * 64 + 1 / 256.0f)); }
FT_Fixed fixed(float v) { return FT_Fixed(v * 65536); }

struct Outliner {
    Path path;
    FT_Vector at{};
    bool open = false;

    static Point to(const FT_Vector& p) { return {float(p.x) / 64, -float(p.y) / 64}; }
    bool moves(const FT_Vector& p) const { return p.x != at.x || p.y != at.y; }
    void go(const FT_Vector& p) {
        if (!open) path.moveTo(to(at));
        open = true, at = p;
    }
    void end() {
        if (open) path.close();
        open = false;
    }
    static Outliner& of(void* p) { return *static_cast<Outliner*>(p); }
};

Path pathOf(FT_Outline& outline) {
    static const FT_Outline_Funcs funcs{
        [](const FT_Vector* p, void* o) { Outliner::of(o).end(), Outliner::of(o).at = *p; return 0; },
        [](const FT_Vector* p, void* o) {
            auto& s = Outliner::of(o);
            if (s.moves(*p)) s.go(*p), s.path.lineTo(s.to(*p));
            return 0;
        },
        [](const FT_Vector* c, const FT_Vector* p, void* o) {
            auto& s = Outliner::of(o);
            if (s.moves(*c) || s.moves(*p)) s.go(*p), s.path.quadTo(s.to(*c), s.to(*p));
            return 0;
        },
        [](const FT_Vector* c, const FT_Vector* d, const FT_Vector* p, void* o) {
            auto& s = Outliner::of(o);
            if (s.moves(*c) || s.moves(*d) || s.moves(*p)) s.go(*p), s.path.cubicTo(s.to(*c), s.to(*d), s.to(*p));
            return 0;
        },
        0, 0};
    Outliner out;
    if (FT_Outline_Decompose(&outline, &funcs, &out)) return {};
    out.end();
    if (outline.flags & FT_OUTLINE_EVEN_ODD_FILL) out.path.rule = FillRule::EvenOdd;
    return std::move(out.path);
}

class FreeTypeFace final : public Face {
public:
    /// `bold` and `lean`: what fontconfig would have done to a face that is
    /// neither, where there is none that is.
    FreeTypeFace(FT_Face face, std::shared_ptr<const void> keep, std::string family, FontStyle style, bool bold = false,
                 const Matrix& lean = {})
        : face_(face), keep_(std::move(keep)), bold_(bold && FT_IS_SCALABLE(face)), lean_(lean) {
        family_ = std::move(family);
        style_ = style;
        unitsPerEm_ = face_->units_per_EM;
        if (const auto* head = static_cast<TT_Header*>(FT_Get_Sfnt_Table(face_, FT_SFNT_HEAD)); !unitsPerEm_ && head) {
            unitsPerEm_ = head->Units_Per_EM;   // (a font of bitmaps alone)
        }
        if (!unitsPerEm_) unitsPerEm_ = 1000;
        // One of symbols alone has them where no text would look.
        if (!face_->charmap) FT_Select_Charmap(face_, FT_ENCODING_MS_SYMBOL);
    }
    ~FreeTypeFace() override {
        std::lock_guard lock(sys().mutex);
        FT_Done_Face(face_);
    }

    void restyle(FontStyle style) { style_ = style; }

    uint16_t glyph(char32_t c) const override {
        std::lock_guard lock(mutex_);
        return uint16_t(FT_Get_Char_Index(face_, c));
    }

    std::vector<uint8_t> table(uint32_t tag) const override {
        std::lock_guard lock(mutex_);
        FT_ULong size = 0;
        if (!tag || FT_Load_Sfnt_Table(face_, tag, 0, nullptr, &size)) return {};
        std::vector<uint8_t> out(size);
        if (FT_Load_Sfnt_Table(face_, tag, 0, out.data(), &size)) return {};
        return out;
    }

    std::vector<std::pair<uint32_t, float>> axes() const override {
        std::lock_guard lock(mutex_);
        std::vector<std::pair<uint32_t, float>> out;
        FT_MM_Var* all = nullptr;
        if (!FT_HAS_MULTIPLE_MASTERS(face_) || FT_Get_MM_Var(face_, &all)) return out;
        std::vector<FT_Fixed> at(all->num_axis);
        if (!FT_Get_Var_Design_Coordinates(face_, all->num_axis, at.data())) {
            for (FT_UInt k = 0; k < all->num_axis; ++k) out.emplace_back(uint32_t(all->axis[k].tag), float(at[k]) / 65536);
        }
        FT_Done_MM_Var(face_->glyph->library, all);
        return out;
    }

    FaceRef varied(std::span<const std::pair<uint32_t, float>> wanted) const override {
        // Its file is opened again: an FT_Face stands at one place only.
        if (!FT_HAS_MULTIPLE_MASTERS(face_) || (file_.empty() && (!keep_ || !face_->stream || !face_->stream->base))) return nullptr;
        const std::vector<std::pair<uint32_t, float>> stands = axes();
        FT_Face face = nullptr;
        FT_MM_Var* all = nullptr;
        std::lock_guard lock(sys().mutex);
        // (The upper half of an index is an instance of the font's own.)
        if (file_.empty() ? FT_New_Memory_Face(sys().library, face_->stream->base, FT_Long(face_->stream->size), 0, &face)
                          : FT_New_Face(sys().library, file_.c_str(), index_ & 0xFFFF, &face)) {
            return nullptr;
        }
        if (FT_Get_MM_Var(face, &all)) {
            FT_Done_Face(face);
            return nullptr;
        }
        FontStyle style = style_;
        std::vector<FT_Fixed> at(all->num_axis);
        bool ok = !FT_Get_Var_Design_Coordinates(face, all->num_axis, at.data());
        for (FT_UInt k = 0; ok && k < all->num_axis; ++k) {
            const FT_Var_Axis& axis = all->axis[k];
            for (const auto& [tag, value] : stands) {
                if (uint32_t(axis.tag) == tag) at[k] = std::clamp(fixed(value), axis.minimum, axis.maximum);
            }
            for (const auto& [tag, value] : wanted) {
                if (uint32_t(axis.tag) != tag) continue;
                at[k] = std::clamp(fixed(value), axis.minimum, axis.maximum);
                if (tag == FT_MAKE_TAG('w', 'g', 'h', 't')) style.weight = int(float(at[k]) / 65536 + 0.5f);
                if (tag == FT_MAKE_TAG('w', 'd', 't', 'h')) style.stretch = float(at[k]) / 65536;
            }
        }
        ok = ok && !FT_Set_Var_Design_Coordinates(face, all->num_axis, at.data());
        FT_Done_MM_Var(sys().library, all);
        if (!ok) {
            FT_Done_Face(face);
            return nullptr;
        }
        auto made = std::make_shared<FreeTypeFace>(face, keep_, family_, style, bold_, lean_);
        made->file_ = file_, made->index_ = index_;
        return made;
    }
    FaceRef unmade(bool boldness, bool slant) const override {
        const bool bold = bold_ && !boldness, leans = !(lean_ == Matrix{});
        const Matrix lean = slant ? Matrix{} : lean_;
        // (A variable font that is not bold as it can be is not made so.)
        if ((bold == bold_ && !(slant && leans)) || file_.empty() || FT_HAS_MULTIPLE_MASTERS(face_)) return nullptr;
        FT_Face face = nullptr;
        {
            std::lock_guard lock(sys().mutex);
            if (FT_New_Face(sys().library, file_.c_str(), index_, &face)) return nullptr;
        }
        FontStyle style = style_;
        if (bold != bold_) style.weight = 400;
        if (slant && leans) style.italic = false;
        auto made = std::make_shared<FreeTypeFace>(face, keep_, family_, style, bold, lean);
        made->file_ = file_, made->index_ = index_;
        return made;
    }
    /// The file it was opened from, which varied() and unmade() open again.
    void from(const std::string& file, int index) { file_ = file, index_ = index; }

    FontMetrics metrics(float size, Hint hint) const override {
        std::lock_guard lock(mutex_);
        FontMetrics m;
        if (!use(size, size)) return m;
        const float k = size / float(unitsPerEm_);
        const auto* os2 = static_cast<TT_OS2*>(FT_Get_Sfnt_Table(face_, FT_SFNT_OS2));
        if (os2) {
            m.xHeight = k * os2->sxHeight;
            m.strikeout = -k * os2->yStrikeoutPosition, m.strikeoutThickness = k * os2->yStrikeoutSize;
            if (os2->version != 0xFFFF && os2->version >= 2) m.capHeight = k * os2->sCapHeight;
        }
        if (FT_IS_SCALABLE(face_)) {
            constexpr int kUseTypographic = 1 << 7;
            if (os2 && os2->version != 0xFFFF && (os2->fsSelection & kUseTypographic)) {
                m.ascent = -k * os2->sTypoAscender, m.descent = -k * os2->sTypoDescender, m.leading = k * os2->sTypoLineGap;
            } else {
                m.ascent = -k * face_->ascender, m.descent = -k * face_->descender;
                m.leading = k * float(face_->height + face_->descender - face_->ascender);
            }
            m.top = -k * float(face_->bbox.yMax), m.bottom = -k * float(face_->bbox.yMin);
            m.underlineThickness = k * face_->underline_thickness;
            m.underline = -k * float(face_->underline_position + face_->underline_thickness / 2);
            if (m.xHeight == 0) m.xHeight = heightOf('x', hint);
            if (m.capHeight == 0) m.capHeight = heightOf('H', hint);
        } else {
            const FT_Size_Metrics& s = face_->size->metrics;
            const float per = size / (float(s.y_ppem) * 64);
            m.ascent = m.top = -per * float(s.ascender), m.descent = m.bottom = -per * float(s.descender);
            m.leading = per * float(s.height) + m.ascent - m.descent;
            if (const auto* post = static_cast<TT_Postscript*>(FT_Get_Sfnt_Table(face_, FT_SFNT_POST))) {
                m.underline = -k * post->underlinePosition, m.underlineThickness = k * post->underlineThickness;
            }
        }
        if (m.xHeight == 0) m.xHeight = -m.ascent;
        if (m.capHeight == 0) m.capHeight = -m.ascent;
        m.leading = std::max(m.leading, 0.0f);
        return m;
    }

    float advance(uint16_t g, float size, Hint hint) const override {
        std::lock_guard lock(mutex_);
        if (!use(size, size)) return 0;
        FT_Set_Transform(face_, nullptr, nullptr);
        if (!FT_IS_SCALABLE(face_)) {
            if (FT_Load_Glyph(face_, g, flagsFor(hint) | FT_LOAD_BITMAP_METRICS_ONLY)) return 0;
            return float(face_->glyph->advance.x) / 64 * size / float(face_->size->metrics.x_ppem);
        }
        const float more = lean_.a * leftOver(size, face_->size->metrics.x_scale);
        if (most(hint) == Hint::Full && upright(lean_)) {
            // (Its instructions move this too: to whole pixels.)
            return FT_Load_Glyph(face_, g, flagsFor(hint)) ? 0 : more * float(face_->glyph->advance.x) / 64;
        }
        FT_Fixed units = 0;
        if (FT_Get_Advance(face_, g, FT_LOAD_NO_SCALE | FT_LOAD_IGNORE_GLOBAL_ADVANCE_WIDTH, &units)) return 0;
        return more * float(FT_MulDiv(units, face_->size->metrics.x_scale, 64)) / 65536;
    }

    Path outline(uint16_t g, float size, Hint hint) const override {
        Path p;
        {
            std::lock_guard lock(mutex_);
            if (!FT_IS_SCALABLE(face_) || !use(size, size)) return p;
            const float more = leftOver(size, face_->size->metrics.y_scale);
            transform({lean_.a * more, lean_.b * more, lean_.c * more, lean_.d * more, 0, 0});
            if (FT_Load_Glyph(face_, g, flagsFor(upright(lean_) ? hint : Hint::None)) ||
                face_->glyph->format != FT_GLYPH_FORMAT_OUTLINE) {
                return p;
            }
            p = pathOf(face_->glyph->outline);
        }
        return bold_ && !p.empty() ? bolder(p, size) : p;
    }

    bool mask(uint16_t g, float size, const Matrix& m, Point origin, Hint hint, GlyphMask& out) const override {
        if (bold_) return false;
        std::lock_guard lock(mutex_);
        const Matrix all = m * Matrix{size * lean_.a, size * lean_.b, size * lean_.c, size * lean_.d, 0, 0};
        // As wide and as tall a letter as this comes to once it is turned
        // upright, so that it is fitted to pixels at that; then the rest.
        float wide = all.a, tall = all.d;
        if (!(all.b == 0 && all.c == 0 && all.a > 0 && all.d > 0)) {
            wide = std::hypot(all.a, all.b);
            tall = wide > 0 ? std::fabs(all.a * all.d - all.b * all.c) / wide : 0;
        }
        if (!(wide > 0 && tall > 0) || !use(wide, tall)) return false;
        const FT_Size_Metrics& s = face_->size->metrics;
        if (!FT_IS_SCALABLE(face_)) {
            return bitmap(g, {all.a / s.x_ppem, all.b / s.x_ppem, all.c / s.y_ppem, all.d / s.y_ppem, origin.x, origin.y}, hint, out);
        }
        const float x = leftOver(wide, s.x_scale) / wide, y = leftOver(tall, s.y_scale) / tall;
        transform({all.a * x, all.b * x, all.c * y, all.d * y, 0, 0});
        if (FT_Load_Glyph(face_, g, flagsFor(upright(all) ? hint : Hint::None))) return false;
        FT_GlyphSlot slot = face_->glyph;
        if (slot->format != FT_GLYPH_FORMAT_OUTLINE || slot->outline.n_contours == 0) return false;
        FT_Outline_Translate(&slot->outline, FT_Pos(origin.x * 64), -FT_Pos(origin.y * 64));
        FT_BBox b;
        FT_Outline_Get_CBox(&slot->outline, &b);
        b = {b.xMin >> 6, b.yMin >> 6, (b.xMax + 63) >> 6, (b.yMax + 63) >> 6};
        out.color = false;
        out.bounds = {int(b.xMin), int(-b.yMax), int(b.xMax), int(-b.yMin)};
        if (out.bounds.empty() || out.bounds.width() > 4096 || out.bounds.height() > 4096) return false;
        out.pixels.assign(size_t(out.bounds.width()) * size_t(out.bounds.height()), 0);
        FT_Outline_Translate(&slot->outline, -b.xMin * 64, -b.yMin * 64);
        FT_Bitmap to{};
        to.width = unsigned(out.bounds.width()), to.rows = unsigned(out.bounds.height());
        to.pitch = out.bounds.width(), to.buffer = out.pixels.data();
        to.pixel_mode = FT_PIXEL_MODE_GRAY, to.num_grays = 256;
        return !FT_Outline_Get_Bitmap(slot->library, &slot->outline, &to);
    }

private:
    static bool upright(const Matrix& m) { return (m.b == 0 && m.c == 0) || (m.a == 0 && m.d == 0); }

    /// What is installed follows fontconfig's slight hinting; a page's own faces
    /// are hinted in full, as Chromium has them.
    Hint most(Hint hint) const { return hint == Hint::Full && !file_.empty() ? Hint::Slight : hint; }
    FT_Int32 flagsFor(Hint hint) const {
        hint = most(hint);
        const FT_Int32 flags = FT_LOAD_IGNORE_GLOBAL_ADVANCE_WIDTH |
                               (hint == Hint::None     ? FT_LOAD_NO_HINTING
                                : hint == Hint::Slight ? FT_LOAD_TARGET_LIGHT   // up and down alone
                                                       : FT_LOAD_TARGET_NORMAL);
        return flags | (FT_IS_SCALABLE(face_) ? FT_LOAD_NO_BITMAP : FT_LOAD_COLOR);
    }

    // FreeType has no size below one: what is left to scale by, of a size that is.
    float leftOver(float size, FT_Fixed scale) const {
        return size < 1 ? size / (float(face_->units_per_EM) * (float(scale) / 65536) / 64) : 1;
    }

    // y goes up in FreeType.
    void transform(const Matrix& m) const {
        FT_Matrix to{fixed(m.a), fixed(-m.c), fixed(-m.b), fixed(m.d)};
        FT_Set_Transform(face_, &to, nullptr);
    }

    // Sets the size, or of a font of bitmaps the one next above it. A few are
    // kept: setting one runs the font's own program.
    bool use(float wide, float tall) const {
        if (!(wide > 0 && tall > 0) || !std::isfinite(wide) || !std::isfinite(tall)) return false;
        const FT_F26Dot6 x = dot6(wide), y = dot6(tall);
        const auto had = std::find_if(sizes_.begin(), sizes_.end(), [&](const Sized& s) { return s.x == x && s.y == y; });
        if (had != sizes_.end()) {
            std::rotate(sizes_.begin(), had, had + 1);
            return !FT_Activate_Size(sizes_.front().size);
        }
        FT_Size made = nullptr;
        if (FT_New_Size(face_, &made)) return false;
        if (FT_Activate_Size(made) || (FT_IS_SCALABLE(face_) ? FT_Set_Char_Size(face_, x, y, 72, 72) : select(y))) {
            FT_Done_Size(made);
            return false;
        }
        if (sizes_.size() == 8) FT_Done_Size(sizes_.back().size), sizes_.pop_back();
        sizes_.insert(sizes_.begin(), {made, x, y});
        return true;
    }

    FT_Error select(FT_Pos y) const {
        int best = -1;
        FT_Pos at = 0;
        for (int k = 0; k < face_->num_fixed_sizes; ++k) {
            const FT_Pos s = face_->available_sizes[k].y_ppem;
            if (best < 0 || (at < y ? s > at : s >= y && s < at)) best = k, at = s;
        }
        return best < 0 ? FT_Error(FT_Err_Invalid_Pixel_Size) : FT_Select_Size(face_, best);
    }

    float heightOf(char c, Hint hint) const {
        FT_Set_Transform(face_, nullptr, nullptr);
        const FT_UInt g = FT_Get_Char_Index(face_, FT_ULong(c));
        if (!g || FT_Load_Glyph(face_, g, flagsFor(hint)) || face_->glyph->format != FT_GLYPH_FORMAT_OUTLINE) return 0;
        FT_BBox b;
        FT_Outline_Get_CBox(&face_->glyph->outline, &b);
        return float(b.yMax) / 64;
    }

    // A glyph that is a picture in one colour, by `m`.
    bool bitmap(uint16_t g, const Matrix& m, Hint hint, GlyphMask& out) const {
        FT_Set_Transform(face_, nullptr, nullptr);
        if (FT_Load_Glyph(face_, g, flagsFor(hint) | FT_LOAD_RENDER)) return false;
        const FT_GlyphSlot slot = face_->glyph;
        const FT_Bitmap& from = slot->bitmap;
        const bool mono = from.pixel_mode == FT_PIXEL_MODE_MONO;
        if ((!mono && from.pixel_mode != FT_PIXEL_MODE_GRAY) || !from.width || !from.rows) return false;
        const int w = int(from.width), h = int(from.rows);
        const auto at = [&](int x, int y) -> float {
            if (x < 0 || y < 0 || x >= w || y >= h) return 0;
            const uint8_t* row = from.buffer + ptrdiff_t(y) * from.pitch;
            return mono ? (row[x >> 3] >> (7 - (x & 7)) & 1 ? 255.0f : 0.0f) : float(row[x]);
        };
        const Matrix place = m * Matrix::translate(float(slot->bitmap_left), -float(slot->bitmap_top));
        const float det = place.a * place.d - place.b * place.c;
        out.color = false;
        out.bounds = place.map(Rect{0, 0, float(w), float(h)}).roundOut();
        if (det == 0 || out.bounds.empty() || out.bounds.width() > 4096 || out.bounds.height() > 4096) return false;
        out.pixels.clear();
        for (int y = out.bounds.top; y < out.bounds.bottom; ++y) {
            for (int x = out.bounds.left; x < out.bounds.right; ++x) {
                const float dx = float(x) + 0.5f - place.e, dy = float(y) + 0.5f - place.f;
                const float u = (place.d * dx - place.c * dy) / det - 0.5f, v = (place.a * dy - place.b * dx) / det - 0.5f;
                const int i = int(std::floor(u)), j = int(std::floor(v));
                const float s = u - float(i), t = v - float(j);
                out.pixels.push_back(uint8_t((at(i, j) * (1 - s) + at(i + 1, j) * s) * (1 - t) +
                                             (at(i, j + 1) * (1 - s) + at(i + 1, j + 1) * s) * t + 0.5f));
            }
        }
        return true;
    }

    struct Sized {
        FT_Size size;
        FT_F26Dot6 x, y;
    };

    mutable std::mutex mutex_;   // a FreeType face is one thread's at a time
    FT_Face face_;
    std::shared_ptr<const void> keep_;
    std::string file_;
    int index_ = 0;
    bool bold_;
    Matrix lean_;
    mutable std::vector<Sized> sizes_;   // the latest first
};

// ---- fontconfig ------------------------------------------------------------------

template <auto Destroy>
struct With {
    void operator()(auto* p) const { Destroy(p); }
};
using Pattern = std::unique_ptr<FcPattern, With<FcPatternDestroy>>;
using CharSet = std::unique_ptr<FcCharSet, With<FcCharSetDestroy>>;

const FcChar8* text(const std::string& s) { return reinterpret_cast<const FcChar8*>(s.c_str()); }

int number(const FcPattern* p, const char* what, int otherwise) {
    int v = 0;
    return FcPatternGetInteger(p, what, 0, &v) == FcResultMatch ? v : otherwise;
}

Pattern asked(FontStyle style) {
    Pattern p(FcPatternCreate());
    FcPatternAddInteger(p.get(), FC_WEIGHT, int(FcWeightFromOpenTypeDouble(style.weight)));
    FcPatternAddInteger(p.get(), FC_WIDTH, int(style.stretch + 0.5f));   // (fontconfig has them in percent)
    FcPatternAddInteger(p.get(), FC_SLANT, style.italic ? FC_SLANT_ITALIC : FC_SLANT_ROMAN);
    return p;
}

// With what the system's settings add to what is asked for.
void complete(FcPattern* p) {
    FcConfigSubstitute(sys().config, p, FcMatchPattern);
    FcDefaultSubstitute(p);
}

Pattern best(FcPattern* p) {
    FcResult result;
    return Pattern(FcFontMatch(sys().config, p, &result));
}

// The families asked for, without those that are only there so that something
// is found: these have a weak binding and come last.
std::vector<const FcChar8*> familiesAsked(const FcPattern* asked) {
    std::vector<const FcChar8*> names;
    size_t strong = 0;
    FcValue v;
    FcValueBinding binding;
    for (int k = 0; FcPatternGetWithBinding(asked, FC_FAMILY, k, &v, &binding) == FcResultMatch; ++k) {
        if (v.type != FcTypeString) continue;
        names.push_back(v.u.s);
        if (binding != FcValueBindingWeak) strong = names.size();
    }
    if (strong) names.resize(strong);
    return names;
}

// Whether `found` is of one of them.
bool ofFamily(const std::vector<const FcChar8*>& names, const FcPattern* found) {
    FcChar8* name = nullptr;
    for (int k = 0; FcPatternGetString(found, FC_FAMILY, k, &name) == FcResultMatch; ++k) {
        for (const FcChar8* n : names) {
            if (!FcStrCmpIgnoreCase(n, name)) return true;
        }
    }
    return false;
}

// Whether any font there is is: a match weighs each of them, thousands on some
// machines, and finds another family's when none is.
bool anyOfFamily(const std::vector<const FcChar8*>& names) {
    for (const FcSetName set : {FcSetSystem, FcSetApplication}) {
        const FcFontSet* fonts = FcConfigGetFonts(sys().config, set);
        for (int k = 0; fonts && k < fonts->nfont; ++k) {
            if (ofFamily(names, fonts->fonts[k])) return true;
        }
    }
    return false;
}

FaceRef faceOf(const Pattern& found) {
    FcChar8 *file = nullptr, *family = nullptr;
    if (!found || !sys().library || FcPatternGetString(found.get(), FC_FILE, 0, &file) != FcResultMatch) return nullptr;
    System::Made made;
    made.file = reinterpret_cast<const char*>(file);
    made.index = number(found.get(), FC_INDEX, 0);
    made.style = {int(FcWeightToOpenTypeDouble(number(found.get(), FC_WEIGHT, FC_WEIGHT_REGULAR)) + 0.5),
                  number(found.get(), FC_SLANT, FC_SLANT_ROMAN) != FC_SLANT_ROMAN,
                  float(number(found.get(), FC_WIDTH, FC_WIDTH_NORMAL))};
    FcBool is = FcFalse;
    made.bold = FcPatternGetBool(found.get(), FC_EMBOLDEN, 0, &is) == FcResultMatch && is;
    // (Of a font of bitmaps the matrix is what its size was asked for by.)
    FcMatrix* m = nullptr;
    if ((FcPatternGetBool(found.get(), FC_OUTLINE, 0, &is) != FcResultMatch || is) &&
        FcPatternGetMatrix(found.get(), FC_MATRIX, 0, &m) == FcResultMatch) {
        made.lean = {float(m->xx), float(-m->yx), float(-m->xy), float(m->yy), 0, 0};
    }
    FcPatternGetString(found.get(), FC_FAMILY, 0, &family);

    std::lock_guard lock(sys().facesMutex);
    for (const System::Made& had : sys().faces) {
        if (had.file == made.file && had.index == made.index && had.bold == made.bold && had.lean == made.lean &&
            had.style == made.style) return had.face;
    }
    FT_Face face = nullptr;
    {
        std::lock_guard opening(sys().mutex);
        if (FT_New_Face(sys().library, made.file.c_str(), made.index, &face)) return nullptr;
    }
    auto opened = std::make_shared<FreeTypeFace>(face, nullptr, family ? reinterpret_cast<const char*>(family) : "", made.style,
                                                 made.bold, made.lean);
    opened->from(made.file, made.index);
    made.face = std::move(opened);
    sys().faces.push_back(made);
    return made.face;
}

} // namespace

FaceRef matchFamily(const std::string& family, FontStyle style) {
    {
        std::lock_guard lock(sys().answersMutex);
        for (const System::Answer& a : sys().answers) {
            if (a.style == style && a.family == family) return a.face;
        }
    }
    const Pattern p = asked(style);
    FcPatternAddString(p.get(), FC_FAMILY, text(family));
    complete(p.get());
    const std::vector<const FcChar8*> names = familiesAsked(p.get());
    FaceRef face;
    if (anyOfFamily(names)) {
        const Pattern found = best(p.get());
        if (found && ofFamily(names, found.get())) face = faceOf(found);
    }
    std::lock_guard lock(sys().answersMutex);
    if (sys().answers.size() >= 256) sys().answers.clear();
    sys().answers.push_back({family, style, face});
    return face;
}

FaceRef matchDefault(FontStyle style) {
    const Pattern p = asked(style);
    complete(p.get());
    return faceOf(best(p.get()));
}

FaceRef matchCharacter(const std::string& family, FontStyle style, char32_t c, const std::string& language) {
    const Pattern p = asked(style);
    if (!language.empty()) {
        // (fontconfig knows Chinese by where it is written.)
        const std::string lang = language == "zh-Hans" ? "zh-cn" : language == "zh-Hant" ? "zh-tw" : language;
        FcPatternAddString(p.get(), FC_LANG, text(lang));
    }
    if (!family.empty()) {
        FcValue name;
        name.type = FcTypeString;
        name.u.s = text(family);
        FcPatternAddWeak(p.get(), FC_FAMILY, name, FcFalse);
    }
    const CharSet chars(FcCharSetCreate());
    FcCharSetAddChar(chars.get(), c);
    FcPatternAddCharSet(p.get(), FC_CHARSET, chars.get());
    complete(p.get());
    const Pattern found = best(p.get());
    FcCharSet* has = nullptr;
    for (int k = 0; found && FcPatternGetCharSet(found.get(), FC_CHARSET, k, &has) == FcResultMatch; ++k) {
        if (FcCharSetHasChar(has, c)) return faceOf(found);
    }
    return nullptr;
}

FaceRef loadFace(std::shared_ptr<const void> keep, const void* data, size_t size) {
    if (!sys().library || !data || size == 0 || size > size_t(1) << 30) return nullptr;
    FT_Face face = nullptr;
    {
        std::lock_guard lock(sys().mutex);
        if (FT_New_Memory_Face(sys().library, static_cast<const FT_Byte*>(data), FT_Long(size), 0, &face)) return nullptr;
    }
    FontStyle style{face->style_flags & FT_STYLE_FLAG_BOLD ? 700 : 400, (face->style_flags & FT_STYLE_FLAG_ITALIC) != 0};
    if (const auto* os2 = static_cast<TT_OS2*>(FT_Get_Sfnt_Table(face, FT_SFNT_OS2)); os2 && os2->version != 0xFFFF) {
        style.weight = os2->usWeightClass;
        style.italic = style.italic || (os2->fsSelection & 1 << 9);
    }
    const std::string family = face->family_name ? face->family_name : "";
    auto made = std::make_shared<FreeTypeFace>(face, std::move(keep), family, style);
    // A variable font is as heavy as it stands on its axis.
    for (const auto& [tag, at] : made->axes()) {
        if (tag == FT_MAKE_TAG('w', 'g', 'h', 't') && at >= 1 && at <= 1000) style.weight = int(at + 0.5f);
        else if (tag == FT_MAKE_TAG('s', 'l', 'n', 't') || tag == FT_MAKE_TAG('i', 't', 'a', 'l')) style.italic = style.italic || at != 0;
    }
    made->restyle(style);
    return made;
}

std::vector<std::string> fontFamilies() {
    std::vector<std::string> out;
    for (const FcSetName set : {FcSetSystem, FcSetApplication}) {
        const FcFontSet* fonts = FcConfigGetFonts(sys().config, set);
        for (int k = 0; fonts && k < fonts->nfont; ++k) {
            FcChar8* name = nullptr;
            for (int n = 0; FcPatternGetString(fonts->fonts[k], FC_FAMILY, n, &name) == FcResultMatch; ++n) {
                out.emplace_back(reinterpret_cast<const char*>(name));
            }
        }
    }
    std::sort(out.begin(), out.end());
    out.erase(std::unique(out.begin(), out.end()), out.end());
    return out;
}

} // namespace bro::gfx
