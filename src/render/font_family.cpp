#include "render/font_family.h"
#include "render/system_fonts.h"


#include <cctype>
#include <chrono>
#include <sstream>
#include <string>
#include <utility>

namespace bro::render {

namespace {

// CSS generic family name -> real platform font name (must stay in sync
// across every renderer; this is the one table).
const char* resolveGenericFamily(const std::string& name) {
#ifdef _WIN32
    if (name == "sans-serif")  return "Arial";
    if (name == "serif")       return "Times New Roman";
    if (name == "monospace")   return "Consolas";
    if (name == "cursive")     return "Comic Sans MS";
    if (name == "fantasy")     return "Impact";
    if (name == "system-ui")   return "Segoe UI";
#elif defined(__APPLE__)
    if (name == "sans-serif")  return "Arial";
    if (name == "serif")       return "Times New Roman";
    if (name == "monospace")   return "Menlo";
    if (name == "cursive")     return "Apple Chancery";
    if (name == "fantasy")     return "Papyrus";
    if (name == "system-ui")   return "Helvetica Neue";
#else
    if (name == "sans-serif")  return "Liberation Sans";
    if (name == "serif")       return "Liberation Serif";
    if (name == "cursive")     return "DejaVu Sans";
    if (name == "fantasy")     return "DejaVu Sans";
    if (name == "system-ui")   return "Liberation Sans";
#endif
    return nullptr;
}

bool equalsIgnoreAsciiCase(std::string_view a, std::string_view b) {
    if (a.size() != b.size()) return false;
    for (size_t i = 0; i < a.size(); ++i) {
        char x = a[i], y = b[i];
        if (x >= 'A' && x <= 'Z') x = char(x - 'A' + 'a');
        if (y >= 'A' && y <= 'Z') y = char(y - 'A' + 'a');
        if (x != y) return false;
    }
    return true;
}

// Rank of a face's weight for a desired weight under CSS Fonts 4 §5.2
// (lower is better). Three bands, each ordered by distance.
int weightRank(int desired, int face) {
    constexpr int kBand = 10000;
    if (desired >= 400 && desired <= 500) {
        if (face >= desired && face <= 500) return face - desired;
        if (face < desired) return kBand + (desired - face);
        return 2 * kBand + (face - 500);
    }
    if (desired < 400) {
        if (face <= desired) return desired - face;
        return kBand + (face - desired);
    }
    if (face >= desired) return face - desired;
    return kBand + (desired - face);
}

} // namespace

CustomFontMatch matchCustomFontFace(const FontFaceList& faces, std::string_view family, int weight, bool italic) {
    CustomFontMatch best;
    bool bestStyleMatches = false;
    int bestRank = 0;
    for (const auto& f : faces) {
        if (!f.face || !equalsIgnoreAsciiCase(f.family, family)) continue;
        const bool styleMatches = f.italic == italic;
        const int rank = weightRank(weight, f.weight);
        // Style narrows first: a face of the wanted style beats any weight
        // of the other style.
        if (!best.face || (styleMatches && !bestStyleMatches) ||
            (styleMatches == bestStyleMatches && rank <= bestRank)) {
            best.face = &f;
            bestStyleMatches = styleMatches;
            bestRank = rank;
        }
    }
    if (best.face) {
        best.syntheticBold = weight >= 600 && best.face->weight < 600;
        best.syntheticItalic = italic && !best.face->italic;
    }
    return best;
}

// The name a browser tries when a family is not installed (Blink's
// AlternateFamilyName, WebKit's too): Courier and Courier New, Times and
// Times New Roman, Arial and Helvetica stand in for each other, so a page's
// `font: 12px Courier` on Linux is Liberation Mono (Courier New's metric
// twin) and not the default face.
static const char* alternateFamilyName(const std::string& name) {
    static const std::pair<const char*, const char*> kPairs[] = {
        {"courier", "Courier New"}, {"courier new", "Courier"}, {"times", "Times New Roman"},
        {"times new roman", "Times"}, {"arial", "Helvetica"}, {"helvetica", "Arial"}};
    std::string lower = name;
    for (char& ch : lower) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    for (const auto& [from, to] : kPairs)
        if (lower == from) return to;
    return nullptr;
}

static gfx::FaceRef installed(const std::string& name, gfx::FontStyle style) {
    const auto t0 = std::chrono::steady_clock::now();
    gfx::FaceRef face = gfx::matchFamily(name, style);
    noteFontLookup("matchFamily", name.c_str(), -1,
                   std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count());
    return face;
}

static gfx::FaceRef installedFace(std::string_view cssFamily, gfx::FontStyle style, const FontFaceList* faces,
                                  CustomFontMatch& match) {
    std::istringstream stream{std::string(cssFamily)};
    std::string name;
    while (std::getline(stream, name, ',')) {
        while (!name.empty() && (name.front() == ' ' || name.front() == '\'' || name.front() == '"')) name.erase(name.begin());
        while (!name.empty() && (name.back() == ' ' || name.back() == '\'' || name.back() == '"')) name.pop_back();
        if (name.empty()) continue;
        if (faces) {
            match = matchCustomFontFace(*faces, name, style.weight, style.italic);
            if (match.face) return match.face->face;
        }
        if (const char* resolved = resolveGenericFamily(name)) {
            if (auto face = installed(resolved, style)) return face;
        }
        // Faces with an OpenType MATH table, on every platform.
        if (name == "math")
            for (const char* known : {"Cambria Math", "STIX Two Math", "Latin Modern Math", "Noto Sans Math",
                                      "TeX Gyre DejaVu Math", "Asana Math"})
                if (auto face = installed(known, style)) return face;
        if (auto face = installed(name, style)) return face;
#if !defined(_WIN32) && !defined(__APPLE__)
        if (name == "monospace") {
            if (auto face = installed("Liberation Mono", style)) return face;
        }
#endif
        if (const char* alternate = alternateFamilyName(name))
            if (auto face = installed(alternate, style)) return face;
    }
#if !defined(_WIN32) && !defined(__APPLE__)
    // Blink/Chromium falls back to the UA default serif face (Liberation Serif
    // on Linux) when no family in the CSS list is installed, rather than
    // fontconfig's generic sans default.
    if (const char* serif = resolveGenericFamily("serif")) {
        if (auto face = installed(serif, style)) return face;
    }
#endif
    return gfx::matchDefault(style);
}

gfx::Font resolveFont(std::string_view cssFamily, float size, gfx::FontStyle style, const FontFaceList* faces,
                      bool geometric) {
    CustomFontMatch match;
    gfx::Font font;
    font.face = installedFace(cssFamily, style, faces, match);
    font.size = size;
    font.bold = match.syntheticBold;
    // The slant browsers synthesize: a quarter of the height.
    if (match.syntheticItalic) font.skewX = -0.25f;
#if !defined(_WIN32) && !defined(__APPLE__)
    // What is installed follows fontconfig's slight hinting; a page's own faces
    // are hinted in full, as Chromium has them.
    font.hint = match.face ? gfx::Hint::Full : gfx::Hint::Slight;
#else
    font.hint = gfx::Hint::Full;
#endif
    // Outlines and advances as the face has them, so that drawn glyphs, their
    // widths and their paths all agree.
    if (geometric) font.hint = gfx::Hint::None;
    return font;
}

} // namespace bro::render
