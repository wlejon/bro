#include "render/font_family.h"
#include "render/system_font_mgr.h"

#include <include/core/SkFont.h>
#include <include/core/SkFontTypes.h>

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

} // namespace

namespace {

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

CustomFontMatch matchCustomFontFace(const std::vector<CustomFontFace>& faces,
                                    std::string_view family,
                                    int weight, bool italic) {
    CustomFontMatch best;
    bool bestStyleMatches = false;
    int bestRank = 0;
    for (const auto& f : faces) {
        if (!f.typeface || !equalsIgnoreAsciiCase(f.family, family)) continue;
        const bool styleMatches = f.italic == italic;
        const int rank = weightRank(weight, f.weight);
        // Style narrows first: a face of the wanted style beats any weight
        // of the other style.
        if (!best.face || (styleMatches && !bestStyleMatches) ||
            (styleMatches == bestStyleMatches && rank < bestRank)) {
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

void applyFontSynthesis(SkFont& font, const CustomFontMatch& match) {
    if (match.syntheticBold) font.setEmbolden(true);
    // Skia's (and Blink's) synthetic oblique: a 1/4 horizontal skew.
    if (match.syntheticItalic) font.setSkewX(-0.25f);
}

void applyGeometricOutlines(SkFont& font) {
    font.setHinting(SkFontHinting::kNone);
    font.setLinearMetrics(true);
    font.setBaselineSnap(false);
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

sk_sp<SkTypeface> resolveFontFamilyList(std::string_view cssFamily,
                                         SkFontStyle style,
                                         SkFontMgr* mgr) {
    static const std::vector<CustomFontFace> kNone;
    return resolveFontFamilyList(cssFamily, style, mgr, kNone, nullptr);
}

sk_sp<SkTypeface> resolveFontFamilyList(std::string_view cssFamily,
                                         SkFontStyle style,
                                         SkFontMgr* mgr,
                                         const std::vector<CustomFontFace>& faces,
                                         CustomFontMatch* match) {
    if (match) *match = {};
    if (!mgr) return nullptr;

    // CSS font-family is comma-separated — try each name in order.
    std::istringstream stream{std::string(cssFamily)};
    std::string name;
    while (std::getline(stream, name, ',')) {
        while (!name.empty() && (name.front() == ' ' || name.front() == '\'' || name.front() == '"')) name.erase(name.begin());
        while (!name.empty() && (name.back() == ' ' || name.back() == '\'' || name.back() == '"')) name.pop_back();
        if (name.empty()) continue;
        if (!faces.empty()) {
            CustomFontMatch m = matchCustomFontFace(
                faces, name, style.weight(), style.slant() != SkFontStyle::kUpright_Slant);
            if (m.face) {
                if (match) *match = m;
                return m.face->typeface;
            }
        }
        if (const char* resolved = resolveGenericFamily(name)) {
            if (auto tf = sk_sp<SkTypeface>(mgr->matchFamilyStyle(resolved, style))) return tf;
        }
        const auto t0 = std::chrono::steady_clock::now();
        auto tf = sk_sp<SkTypeface>(mgr->matchFamilyStyle(name.c_str(), style));
        noteFontLookup("matchFamilyStyle", name.c_str(), -1,
                       std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count());
        if (tf) return tf;
#if !defined(_WIN32) && !defined(__APPLE__)
        if (name == "monospace") {
            if (auto tfMono = sk_sp<SkTypeface>(mgr->matchFamilyStyle("Liberation Mono", style))) return tfMono;
        }
#endif
        if (const char* alternate = alternateFamilyName(name))
            if (auto tfAlt = sk_sp<SkTypeface>(mgr->matchFamilyStyle(alternate, style))) return tfAlt;
    }
#if !defined(_WIN32) && !defined(__APPLE__)
    // Blink/Chromium falls back to the UA default serif face (Liberation Serif
    // on Linux) when no family in the CSS list is installed, rather than
    // FontConfig's generic sans default.
    if (const char* serifFallback = resolveGenericFamily("serif")) {
        if (auto tfSerif = sk_sp<SkTypeface>(mgr->matchFamilyStyle(serifFallback, style))) return tfSerif;
    }
#endif
    if (auto tf = mgr->matchFamilyStyle(nullptr, style)) return tf;
    // DirectWrite has no null-family default; the legacy lookup picks the
    // system UI font there.
    return mgr->legacyMakeTypeface(nullptr, style);
}

} // namespace bro::render
