// Fonts on Windows: DirectWrite.

#include "gfx/font.h"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <d2d1.h>
#include <dwrite_3.h>
#include <wrl/client.h>
#include <wrl/implements.h>

namespace bro::gfx {

namespace {

using Microsoft::WRL::ComPtr;

struct System {
    ComPtr<IDWriteFactory5> factory;
    ComPtr<IDWriteFontCollection> fonts;
    ComPtr<IDWriteFontFallback> fallback;
    ComPtr<IDWriteInMemoryFontFileLoader> memory;
    std::mutex mutex;
    std::vector<std::pair<ComPtr<IDWriteFontFace>, FaceRef>> faces;   // one Face for each of the system's
};
System& sys() {
    static System* s = [] {
        auto* made = new System;   // fonts are used until the process ends
        DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory5),
                            reinterpret_cast<IUnknown**>(made->factory.GetAddressOf()));
        if (made->factory) {
            made->factory->GetSystemFontCollection(&made->fonts);
            made->factory->GetSystemFontFallback(&made->fallback);
            if (SUCCEEDED(made->factory->CreateInMemoryFontFileLoader(&made->memory))) {
                made->factory->RegisterFontFileLoader(made->memory.Get());
            }
        }
        return made;
    }();
    return *s;
}

std::wstring wide(const std::string& s) {
    std::wstring out(size_t(MultiByteToWideChar(CP_UTF8, 0, s.data(), int(s.size()), nullptr, 0)), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), int(s.size()), out.data(), int(out.size()));
    return out;
}

std::string narrow(IDWriteLocalizedStrings* names) {
    UINT32 at = 0, length = 0;
    BOOL exists = FALSE;
    if (!names || !names->GetCount()) return {};
    if (FAILED(names->FindLocaleName(L"en-us", &at, &exists)) || !exists) at = 0;
    if (FAILED(names->GetStringLength(at, &length))) return {};
    std::wstring w(length + 1, L'\0');
    if (FAILED(names->GetString(at, w.data(), length + 1))) return {};
    std::string out(size_t(WideCharToMultiByte(CP_UTF8, 0, w.data(), int(length), nullptr, 0, nullptr, nullptr)), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.data(), int(length), out.data(), int(out.size()), nullptr, nullptr);
    return out;
}

// An outline as DirectWrite gives it.
class Sink : public Microsoft::WRL::RuntimeClass<Microsoft::WRL::RuntimeClassFlags<Microsoft::WRL::ClassicCom>,
                                                 IDWriteGeometrySink> {
public:
    Path path;
    void __stdcall SetFillMode(D2D1_FILL_MODE m) override {
        path.rule = m == D2D1_FILL_MODE_ALTERNATE ? FillRule::EvenOdd : FillRule::NonZero;
    }
    void __stdcall SetSegmentFlags(D2D1_PATH_SEGMENT) override {}
    void __stdcall BeginFigure(D2D1_POINT_2F p, D2D1_FIGURE_BEGIN) override { path.moveTo(p.x, p.y); }
    void __stdcall AddLines(const D2D1_POINT_2F* p, UINT32 n) override {
        for (UINT32 k = 0; k < n; ++k) path.lineTo(p[k].x, p[k].y);
    }
    void __stdcall AddBeziers(const D2D1_BEZIER_SEGMENT* s, UINT32 n) override {
        for (UINT32 k = 0; k < n; ++k) {
            path.cubicTo({s[k].point1.x, s[k].point1.y}, {s[k].point2.x, s[k].point2.y}, {s[k].point3.x, s[k].point3.y});
        }
    }
    void __stdcall EndFigure(D2D1_FIGURE_END) override { path.close(); }
    HRESULT __stdcall Close() override { return S_OK; }
};

uint16_t big(const std::vector<uint8_t>& t, size_t at) { return at + 2 <= t.size() ? uint16_t(t[at] << 8 | t[at + 1]) : 0; }

class DWriteFace final : public Face {
public:
    DWriteFace(ComPtr<IDWriteFontFace> face, std::string family, FontStyle style) : face_(std::move(face)) {
        family_ = std::move(family);
        style_ = style;
        face_.As(&face1_);
        face_->GetMetrics(&metrics_);
        unitsPerEm_ = metrics_.designUnitsPerEm;
        glyphs_ = face_->GetGlyphCount();
        const std::vector<uint8_t> maxp = raw(DWRITE_MAKE_OPENTYPE_TAG('m', 'a', 'x', 'p'));
        instructed_ = maxp.size() >= 32 && big(maxp, 0) == 1 && big(maxp, 26) != 0;
        gasp_ = raw(DWRITE_MAKE_OPENTYPE_TAG('g', 'a', 's', 'p'));
    }

    uint16_t glyph(char32_t c) const override {
        const UINT32 code = c;
        UINT16 out = 0;
        face_->GetGlyphIndices(&code, 1, &out);
        return out;
    }

    std::vector<uint8_t> table(uint32_t tag) const override {
        return raw(_byteswap_ulong(tag));   // DirectWrite's tags are the other way round
    }

    std::vector<std::pair<uint32_t, float>> axes() const override {
        std::vector<std::pair<uint32_t, float>> out;
        ComPtr<IDWriteFontFace5> f;
        if (SUCCEEDED(face_.As(&f)) && f->HasVariations()) {
            std::vector<DWRITE_FONT_AXIS_VALUE> v(f->GetFontAxisValueCount());
            if (SUCCEEDED(f->GetFontAxisValues(v.data(), UINT32(v.size())))) {
                for (const auto& a : v) out.emplace_back(_byteswap_ulong(a.axisTag), a.value);
            }
        }
        return out;
    }

    FaceRef varied(std::span<const std::pair<uint32_t, float>> at) const override {
        ComPtr<IDWriteFontFace5> f, made;
        ComPtr<IDWriteFontResource> file;
        if (FAILED(face_.As(&f)) || !f->HasVariations() || FAILED(f->GetFontResource(&file))) return nullptr;
        std::vector<DWRITE_FONT_AXIS_VALUE> values(f->GetFontAxisValueCount());
        std::vector<DWRITE_FONT_AXIS_RANGE> ranges(file->GetFontAxisCount());
        if (FAILED(f->GetFontAxisValues(values.data(), UINT32(values.size()))) ||
            FAILED(file->GetFontAxisRanges(ranges.data(), UINT32(ranges.size())))) {
            return nullptr;
        }
        FontStyle style = style_;
        for (const auto& [tag, wanted] : at) {
            const auto axis = DWRITE_FONT_AXIS_TAG(_byteswap_ulong(tag));
            for (const auto& r : ranges) {
                if (r.axisTag != axis) continue;
                const float value = std::max(r.minValue, std::min(wanted, r.maxValue));
                for (auto& v : values) {
                    if (v.axisTag == axis) v.value = value;
                }
                if (axis == DWRITE_FONT_AXIS_TAG_WEIGHT) style.weight = int(value + 0.5f);
                if (axis == DWRITE_FONT_AXIS_TAG_WIDTH) style.stretch = value;
            }
        }
        // A slant it was given stays; boldness does unless there is a weight now.
        int simulated = face_->GetSimulations();
        for (const auto& [tag, wanted] : at)
            if (_byteswap_ulong(tag) == uint32_t(DWRITE_FONT_AXIS_TAG_WEIGHT)) simulated &= ~DWRITE_FONT_SIMULATIONS_BOLD;
        if (FAILED(file->CreateFontFace(DWRITE_FONT_SIMULATIONS(simulated), values.data(), UINT32(values.size()), &made))) return nullptr;
        ComPtr<IDWriteFontFace> face;
        if (FAILED(made.As(&face))) return nullptr;
        return std::make_shared<DWriteFace>(std::move(face), family_, style);
    }

    FaceRef unmade(bool boldness, bool slant) const override {
        const int had = face_->GetSimulations();
        const int left = had & ~((boldness ? DWRITE_FONT_SIMULATIONS_BOLD : 0) | (slant ? DWRITE_FONT_SIMULATIONS_OBLIQUE : 0));
        if (left == had) return nullptr;
        FontStyle style = style_;
        if (!(left & DWRITE_FONT_SIMULATIONS_BOLD) && (had & DWRITE_FONT_SIMULATIONS_BOLD)) style.weight = 400;
        if (!(left & DWRITE_FONT_SIMULATIONS_OBLIQUE)) style.italic = style.italic && !(had & DWRITE_FONT_SIMULATIONS_OBLIQUE);
        ComPtr<IDWriteFontFace> face;
        ComPtr<IDWriteFontFace5> f, made;
        ComPtr<IDWriteFontResource> file;
        if (SUCCEEDED(face_.As(&f)) && f->HasVariations() && SUCCEEDED(f->GetFontResource(&file))) {
            std::vector<DWRITE_FONT_AXIS_VALUE> values(f->GetFontAxisValueCount());
            if (FAILED(f->GetFontAxisValues(values.data(), UINT32(values.size()))) ||
                FAILED(file->CreateFontFace(DWRITE_FONT_SIMULATIONS(left), values.data(), UINT32(values.size()), &made)) ||
                FAILED(made.As(&face))) {
                return nullptr;
            }
            return std::make_shared<DWriteFace>(std::move(face), family_, style);
        }
        UINT32 count = 0;
        if (FAILED(face_->GetFiles(&count, nullptr)) || count == 0) return nullptr;
        std::vector<IDWriteFontFile*> files(count);
        if (FAILED(face_->GetFiles(&count, files.data()))) return nullptr;
        const HRESULT opened = sys().factory->CreateFontFace(face_->GetType(), count, files.data(), face_->GetIndex(),
                                                             DWRITE_FONT_SIMULATIONS(left), &face);
        for (IDWriteFontFile* one : files)
            if (one) one->Release();
        return SUCCEEDED(opened) ? std::make_shared<DWriteFace>(std::move(face), family_, style) : nullptr;
    }

    FontMetrics metrics(float size, Hint) const override {
        const float k = size / float(unitsPerEm_);
        FontMetrics m;
        m.ascent = -k * metrics_.ascent, m.descent = k * metrics_.descent, m.leading = k * metrics_.lineGap;
        m.xHeight = k * metrics_.xHeight, m.capHeight = k * metrics_.capHeight;
        m.underline = -k * metrics_.underlinePosition, m.underlineThickness = k * metrics_.underlineThickness;
        m.strikeout = -k * metrics_.strikethroughPosition, m.strikeoutThickness = k * metrics_.strikethroughThickness;
        m.top = m.ascent, m.bottom = m.descent;
        if (face1_) {
            DWRITE_FONT_METRICS1 b;
            face1_->GetMetrics(&b);
            m.top = -k * b.glyphBoxTop, m.bottom = -k * b.glyphBoxBottom;
        }
        return m;
    }

    float advance(uint16_t g, float size, Hint) const override {
        DWRITE_GLYPH_METRICS m;
        if (g >= glyphs_ || FAILED(face_->GetDesignGlyphMetrics(&g, 1, &m))) return 0;
        return size * float(m.advanceWidth) / float(unitsPerEm_);
    }

    Path outline(uint16_t g, float size, Hint) const override {
        if (g >= glyphs_) return {};
        const auto sink = Microsoft::WRL::Make<Sink>();
        if (FAILED(face_->GetGlyphRunOutline(size, &g, nullptr, nullptr, 1, FALSE, FALSE, sink.Get()))) return {};
        return std::move(sink->path);
    }

    bool mask(uint16_t g, float size, const Matrix& m, Point origin, Hint hint, GlyphMask& out) const override {
        if (g >= glyphs_) return false;
        // How the font asks to be drawn at this size (its gasp table), else
        // smooth both ways unless its instructions count on a small size.
        const float whole = std::max(1 / 64.0f, std::floor(size * 64 + 0.5f) / 64);
        DWRITE_RENDERING_MODE mode = DWRITE_RENDERING_MODE_NATURAL_SYMMETRIC;
        float em = size;
        if (const int asked = behaviour(int(std::floor(whole + 0.5f))); asked >= 0) {
            if (!(asked & 8)) mode = DWRITE_RENDERING_MODE_NATURAL;
        } else if (size <= 20 && instructed_) {
            mode = DWRITE_RENDERING_MODE_NATURAL;
            em = whole;
        }
        if (hint == Hint::None) mode = DWRITE_RENDERING_MODE_NATURAL_SYMMETRIC;

        const FLOAT advance = 0;
        const DWRITE_GLYPH_OFFSET offset{};
        const DWRITE_GLYPH_RUN run{face_.Get(), em, 1, &g, &advance, &offset, FALSE, 0};
        const DWRITE_MATRIX to{m.a, m.b, m.c, m.d, origin.x, origin.y};
        ComPtr<IDWriteGlyphRunAnalysis> drawn;
        RECT b{};
        if (FAILED(sys().factory->CreateGlyphRunAnalysis(
                &run, &to, mode, DWRITE_MEASURING_MODE_NATURAL,
                hint == Hint::None ? DWRITE_GRID_FIT_MODE_DISABLED : DWRITE_GRID_FIT_MODE_ENABLED,
                DWRITE_TEXT_ANTIALIAS_MODE_GRAYSCALE, 0, 0, &drawn)) ||
            FAILED(drawn->GetAlphaTextureBounds(DWRITE_TEXTURE_ALIASED_1x1, &b)) || b.left >= b.right || b.top >= b.bottom) {
            return false;   // blank, or too large for it
        }
        out.color = false;
        out.bounds = {b.left, b.top, b.right, b.bottom};
        out.pixels.assign(size_t(out.bounds.width()) * size_t(out.bounds.height()), 0);
        return SUCCEEDED(drawn->CreateAlphaTexture(DWRITE_TEXTURE_ALIASED_1x1, &b, out.pixels.data(), UINT32(out.pixels.size())));
    }

private:
    std::vector<uint8_t> raw(UINT32 tag) const {
        const void* data = nullptr;
        UINT32 size = 0;
        void* context = nullptr;
        BOOL exists = FALSE;
        if (FAILED(face_->TryGetFontTable(tag, &data, &size, &context, &exists)) || !exists) return {};
        std::vector<uint8_t> out(static_cast<const uint8_t*>(data), static_cast<const uint8_t*>(data) + size);
        face_->ReleaseFontTable(context);
        return out;
    }

    // The gasp table's flags for a size, or -1 where a newer one says nothing.
    int behaviour(int ppem) const {
        if (big(gasp_, 0) < 1) return -1;
        for (size_t k = 0, n = big(gasp_, 2); k < n; ++k) {
            if (ppem <= big(gasp_, 4 + 4 * k)) return big(gasp_, 6 + 4 * k);
        }
        return -1;
    }

    ComPtr<IDWriteFontFace> face_;
    ComPtr<IDWriteFontFace1> face1_;
    DWRITE_FONT_METRICS metrics_{};
    UINT16 glyphs_ = 0;
    bool instructed_ = false;
    std::vector<uint8_t> gasp_;
};

FaceRef faceOf(ComPtr<IDWriteFontFace> face, const std::string& family, FontStyle style) {
    ComPtr<IDWriteFontFace5> own;
    face.As(&own);
    std::lock_guard lock(sys().mutex);
    for (const auto& [had, made] : sys().faces) {
        if (had == face || (own && own->Equals(had.Get()))) return made;
    }
    auto made = std::make_shared<DWriteFace>(face, family, style);
    sys().faces.emplace_back(std::move(face), made);
    return made;
}

// DWRITE_FONT_STRETCH in percent; 0 is one that is not said.
constexpr float kWidths[10] = {100, 50, 62.5f, 75, 87.5f, 100, 112.5f, 125, 150, 200};

FaceRef faceOf(IDWriteFont* font) {
    ComPtr<IDWriteFontFace> face;
    ComPtr<IDWriteFontFamily> family;
    ComPtr<IDWriteLocalizedStrings> names;
    if (!font || FAILED(font->CreateFontFace(&face))) return nullptr;
    if (SUCCEEDED(font->GetFontFamily(&family))) family->GetFamilyNames(&names);
    // One made bold or slanted is that.
    const int made = font->GetSimulations();
    const int weight = int(font->GetWeight());
    return faceOf(std::move(face), narrow(names.Get()),
                  {made & DWRITE_FONT_SIMULATIONS_BOLD ? std::max(weight, 700) : weight,
                   font->GetStyle() != DWRITE_FONT_STYLE_NORMAL || (made & DWRITE_FONT_SIMULATIONS_OBLIQUE) != 0,
                   kWidths[font->GetStretch() % 10]});
}

DWRITE_FONT_STRETCH widthOf(FontStyle s) {
    int best = 5;
    for (int k = 1; k <= 9; ++k) {
        if (std::fabs(kWidths[k] - s.stretch) < std::fabs(kWidths[best] - s.stretch)) best = k;
    }
    return DWRITE_FONT_STRETCH(best);
}

DWRITE_FONT_STYLE slant(FontStyle s) { return s.italic ? DWRITE_FONT_STYLE_ITALIC : DWRITE_FONT_STYLE_NORMAL; }

// The text a fallback is asked for: one character.
class Asked : public Microsoft::WRL::RuntimeClass<Microsoft::WRL::RuntimeClassFlags<Microsoft::WRL::ClassicCom>,
                                                  IDWriteTextAnalysisSource> {
public:
    std::wstring text;
    std::wstring locale;
    ComPtr<IDWriteNumberSubstitution> numbers;
    HRESULT __stdcall GetTextAtPosition(UINT32 at, const WCHAR** out, UINT32* length) override {
        const bool in = at < text.size();
        *out = in ? text.data() + at : nullptr;
        *length = in ? UINT32(text.size()) - at : 0;
        return S_OK;
    }
    HRESULT __stdcall GetTextBeforePosition(UINT32 at, const WCHAR** out, UINT32* length) override {
        const bool in = at > 0 && at < text.size();
        *out = in ? text.data() : nullptr;
        *length = in ? at : 0;
        return S_OK;
    }
    DWRITE_READING_DIRECTION __stdcall GetParagraphReadingDirection() override {
        return DWRITE_READING_DIRECTION_LEFT_TO_RIGHT;
    }
    HRESULT __stdcall GetLocaleName(UINT32, UINT32* length, const WCHAR** out) override {
        *length = UINT32(text.size());
        *out = locale.c_str();
        return S_OK;
    }
    HRESULT __stdcall GetNumberSubstitution(UINT32, UINT32* length, IDWriteNumberSubstitution** out) override {
        *length = UINT32(text.size());
        *out = numbers.Get();
        return S_OK;
    }
};

} // namespace

FaceRef matchFamily(const std::string& family, FontStyle style) {
    UINT32 at = 0;
    BOOL exists = FALSE;
    ComPtr<IDWriteFontFamily> found;
    ComPtr<IDWriteFont> font;
    if (!sys().fonts || FAILED(sys().fonts->FindFamilyName(wide(family).c_str(), &at, &exists)) || !exists ||
        FAILED(sys().fonts->GetFontFamily(at, &found)) ||
        FAILED(found->GetFirstMatchingFont(DWRITE_FONT_WEIGHT(style.weight), widthOf(style), slant(style), &font))) {
        return nullptr;
    }
    return faceOf(font.Get());
}

FaceRef matchDefault(FontStyle style) {
    NONCLIENTMETRICSW m{};
    m.cbSize = sizeof m;
    if (SystemParametersInfoW(SPI_GETNONCLIENTMETRICS, sizeof m, &m, 0)) {
        const std::wstring w = m.lfMessageFont.lfFaceName;
        std::string name(w.size() * 3, '\0');
        name.resize(size_t(WideCharToMultiByte(CP_UTF8, 0, w.data(), int(w.size()), name.data(), int(name.size()), nullptr, nullptr)));
        if (FaceRef f = matchFamily(name, style)) return f;
    }
    if (FaceRef f = matchFamily("Segoe UI", style)) return f;
    return matchFamily("Arial", style);
}

FaceRef matchCharacter(const std::string& family, FontStyle style, char32_t c, const std::string& language) {
    if (!sys().fallback) return nullptr;
    const auto asked = Microsoft::WRL::Make<Asked>();
    if (c >= 0x10000) {
        asked->text = {wchar_t(0xD800 + ((c - 0x10000) >> 10)), wchar_t(0xDC00 + ((c - 0x10000) & 0x3FF))};
    } else {
        asked->text = {wchar_t(c)};
    }
    WCHAR locale[LOCALE_NAME_MAX_LENGTH] = L"en-us";
    GetUserDefaultLocaleName(locale, LOCALE_NAME_MAX_LENGTH);
    asked->locale = language.empty() ? std::wstring(locale) : wide(language);
    sys().factory->CreateNumberSubstitution(DWRITE_NUMBER_SUBSTITUTION_METHOD_NONE, locale, TRUE, &asked->numbers);
    ComPtr<IDWriteFont> font;
    UINT32 length = 0;
    FLOAT scale = 1;
    // One made bold or slanted, where no such face has the character.
    if (FAILED(sys().fallback->MapCharacters(asked.Get(), 0, UINT32(asked->text.size()), sys().fonts.Get(),
                                             wide(family).c_str(), DWRITE_FONT_WEIGHT(style.weight), slant(style),
                                             widthOf(style), &length, &font, &scale)) || !font) {
        return nullptr;
    }
    return faceOf(font.Get());
}

FaceRef loadFace(std::shared_ptr<const void>, const void* data, size_t size) {
    if (!sys().memory || !data || size == 0 || size > UINT32_MAX) return nullptr;
    ComPtr<IDWriteFontFile> file;
    ComPtr<IDWriteFontFace> face;
    BOOL supported = FALSE;
    DWRITE_FONT_FILE_TYPE fileType;
    DWRITE_FONT_FACE_TYPE faceType;
    UINT32 count = 0;
    // The loader keeps a copy of its own.
    if (FAILED(sys().memory->CreateInMemoryFontFileReference(sys().factory.Get(), data, UINT32(size), nullptr, &file)) ||
        FAILED(file->Analyze(&supported, &fileType, &faceType, &count)) || !supported ||
        FAILED(sys().factory->CreateFontFace(faceType, 1, file.GetAddressOf(), 0, DWRITE_FONT_SIMULATIONS_NONE, &face))) {
        return nullptr;
    }
    std::string family;
    FontStyle style;
    ComPtr<IDWriteFontFace3> named;
    if (SUCCEEDED(face.As(&named))) {
        ComPtr<IDWriteLocalizedStrings> names;
        named->GetFamilyNames(&names);
        family = narrow(names.Get());
        style = {int(named->GetWeight()), named->GetStyle() != DWRITE_FONT_STYLE_NORMAL, kWidths[named->GetStretch() % 10]};
    }
    return std::make_shared<DWriteFace>(std::move(face), std::move(family), style);
}

std::vector<std::string> fontFamilies() {
    std::vector<std::string> out;
    for (UINT32 k = 0, n = sys().fonts ? sys().fonts->GetFontFamilyCount() : 0; k < n; ++k) {
        ComPtr<IDWriteFontFamily> f;
        ComPtr<IDWriteLocalizedStrings> names;
        if (SUCCEEDED(sys().fonts->GetFontFamily(k, &f)) && SUCCEEDED(f->GetFamilyNames(&names))) out.push_back(narrow(names.Get()));
    }
    return out;
}

} // namespace bro::gfx
