#include "render/font_family.h"
#include "render/font_request.h"
#include "render/system_fonts.h"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cmath>
#include <memory>
#include <mutex>
#include <sstream>
#include <string>
#include <tuple>
#include <unordered_map>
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

// How far a face's width is from the one wanted: up to normal, the narrower
// ones come before the wider.
static float stretchRank(float desired, const CustomFontFace& f) {
    const float has = std::clamp(desired, f.stretch, std::max(f.stretch, f.stretchMax));
    const bool first = desired <= 100 ? has <= desired : has >= desired;
    return std::fabs(has - desired) + (first ? 0.0f : 10000.0f);
}

CustomFontMatch matchCustomFontFace(const FontFaceList& faces, std::string_view family, const gfx::FontStyle& style) {
    const int weight = style.weight;
    const bool italic = style.italic;
    CustomFontMatch best;
    std::vector<const CustomFontFace*> alike;
    // Width narrows first, then style: a face of the wanted style beats any
    // weight of the other style.
    std::tuple<float, bool, int> bestRank;
    for (const auto& f : faces.faces) {
        if (!f.face || !equalsIgnoreAsciiCase(f.family, family)) continue;
        const std::tuple<float, bool, int> rank{
            stretchRank(style.stretch, f), f.italic != italic,
            weightRank(weight, std::clamp(weight, f.weight, std::max(f.weight, f.weightMax)))};
        if (!alike.empty() && rank > bestRank) continue;
        if (rank != bestRank) alike.clear();
        alike.push_back(&f);
        bestRank = rank;
    }
    if (alike.empty()) return best;
    std::reverse(alike.begin(), alike.end());
    auto chosen = alike.begin();
    if (alike.size() > 1) {
        const auto spaced = std::find_if(alike.begin(), alike.end(), [](const CustomFontFace* f) { return f->face->has(U' '); });
        if (spaced != alike.end()) chosen = spaced;
    }
    best.face = *chosen;
    best.ahead = static_cast<std::size_t>(chosen - alike.begin());
    alike.erase(chosen);
    best.others = std::move(alike);
    best.syntheticBold = weight >= 600 && std::max(best.face->weight, best.face->weightMax) < 600;
    best.syntheticItalic = italic && !best.face->italic;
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

std::string_view ideographsOf(std::string_view language) {
    const auto part = [&language] {
        const std::size_t end = std::min(language.find_first_of("-_"), language.size());
        const std::string_view out = language.substr(0, end);
        language.remove_prefix(std::min(end + 1, language.size()));
        return out;
    };
    const std::string_view spoken = part();
    if (equalsIgnoreAsciiCase(spoken, "ja")) return "ja";
    if (equalsIgnoreAsciiCase(spoken, "ko")) return "ko";
    if (equalsIgnoreAsciiCase(spoken, "yue")) return "zh-Hant";
    if (!equalsIgnoreAsciiCase(spoken, "zh")) return {};
    while (!language.empty()) {
        const std::string_view where = part();
        if (equalsIgnoreAsciiCase(where, "Hans")) return "zh-Hans";
        for (const char* traditional : {"Hant", "TW", "HK", "MO"})
            if (equalsIgnoreAsciiCase(where, traditional)) return "zh-Hant";
    }
    return "zh-Hans";
}

// The names in a font-family value.
static std::vector<std::string> namesIn(std::string_view cssFamily) {
    std::istringstream stream{std::string(cssFamily)};
    std::vector<std::string> out;
    std::string name;
    while (std::getline(stream, name, ',')) {
        while (!name.empty() && (name.front() == ' ' || name.front() == '\'' || name.front() == '"')) name.erase(name.begin());
        while (!name.empty() && (name.back() == ' ' || name.back() == '\'' || name.back() == '"')) name.pop_back();
        if (!name.empty()) out.push_back(name);
    }
    return out;
}

// The installed face one of those names stands for, or null.
static gfx::FaceRef installedAs(const std::string& name, gfx::FontStyle style) {
    if (const char* resolved = resolveGenericFamily(name)) {
        if (auto face = installed(resolved, style)) return face;
    }
    // Faces with an OpenType MATH table, on every platform.
    if (name == "math")
        for (const char* known : {"Cambria Math", "STIX Two Math", "Latin Modern Math", "Noto Sans Math",
                                  "TeX Gyre DejaVu Math", "Asana Math"})
            if (auto face = installed(known, style)) return face;
    if (name == "emoji")
        for (const char* known : {"Segoe UI Emoji", "Apple Color Emoji", "Noto Color Emoji", "Twemoji"})
            if (auto face = installed(known, style)) return face;
    if (auto face = installed(name, style)) return face;
#if !defined(_WIN32) && !defined(__APPLE__)
    if (name == "monospace") {
        if (auto face = installed("Liberation Mono", style)) return face;
    }
#endif
    if (const char* alternate = alternateFamilyName(name))
        if (auto face = installed(alternate, style)) return face;
    return nullptr;
}

namespace {

constexpr uint32_t kWeightAxis = 0x77676874, kWidthAxis = 0x77647468;   // wght, wdth

// A variable font at `axes`; of those it has not, or stands at already, nothing.
gfx::FaceRef placed(const gfx::FaceRef& face, const htmlayout::css::FontAxes& axes) {
    if (!face || axes.empty()) return face;
    htmlayout::css::FontAxes moved;
    for (const auto& [tag, at] : face->axes())
        for (const auto& [asked, to] : axes)
            if (asked == tag && to != at) moved.emplace_back(tag, to);
    if (moved.empty()) return face;
    static std::mutex mutex;
    static auto& made = *new std::unordered_map<std::string, gfx::FaceRef>;   // fonts are used until the process ends
    const std::string key = std::to_string(face->id()) + ' ' + htmlayout::css::fontAxesText(moved);
    std::lock_guard lock(mutex);
    if (const auto it = made.find(key); it != made.end()) return it->second;
    if (made.size() >= 512) made.clear();
    gfx::FaceRef varied = face->varied(moved);
    return made[key] = varied ? std::move(varied) : face;
}

// A face without what font-synthesis says is not to be made up (FontRequest).
gfx::FaceRef unsynthesized(const gfx::FaceRef& face, int what) {
    if (!face || (what & 3) == 0) return face;
    static std::mutex mutex;
    static auto& known = *new std::unordered_map<uint64_t, gfx::FaceRef>;   // fonts are used until the process ends
    const uint64_t key = static_cast<uint64_t>(face->id()) << 2 | static_cast<uint64_t>(what & 3);
    std::lock_guard lock(mutex);
    if (const auto it = known.find(key); it != known.end()) return it->second;
    gfx::FaceRef plain = face->unmade((what & 1) != 0, (what & 2) != 0);
    return known[key] = plain ? std::move(plain) : face;
}

// The style and design of the text a font is for.
struct Wanted {
    gfx::FontStyle style;
    float size = 0;
    FontRequest request;
    FamilyRulesRef rules;
    std::string language;

    gfx::FaceRef of(const PageFace& page, std::string_view family) const {
        return dressed(placed(page.at(style, request.opticalSizing ? size : 0), request.axes), request.dress, family, rules.get());
    }
    gfx::FaceRef installed(const std::string& name) const {
        return dressed(standing(unsynthesized(installedAs(name, style), request.unsynthesized)), request.dress, name, rules.get());
    }
    // Text's size is to go by a metric of its font, the first one's or a number.
    bool adjusts() const { return request.dress.adjust.value != htmlayout::css::FontSizeAdjust::kNone; }
    // One of the system's variable fonts comes at the nearest of its named designs.
    gfx::FaceRef standing(gfx::FaceRef face) const {
        if (!face) return face;
        htmlayout::css::FontAxes axes;
        if (face->style().weight != style.weight) axes.emplace_back(kWeightAxis, static_cast<float>(style.weight));
        if (face->style().stretch != style.stretch) axes.emplace_back(kWidthAxis, style.stretch);
        for (const auto& [tag, to] : request.axes) {
            std::erase_if(axes, [tag](const auto& a) { return a.first == tag; });
            axes.emplace_back(tag, to);
        }
        return placed(face, axes);
    }
};

// What comes after a font's own face: a page's faces, and installed families,
// which are looked up when a character is first wanted of them.
class RestOfFamilies final : public gfx::MoreFaces {
public:
    explicit RestOfFamilies(const Wanted& wanted) : wanted_(wanted) {}

    void add(PageFaceRef page, std::string name) { rest_.push_back({nullptr, std::move(page), std::move(name)}); }
    void add(std::string name) { rest_.push_back({nullptr, nullptr, std::move(name)}); }
    // One whose characters are not the first font's to draw.
    void addBefore(PageFaceRef page, std::string name) { before_.push_back({nullptr, std::move(page), std::move(name)}); }
    // The first font, before any is asked for a character.
    void follow(const gfx::FaceRef& first) {
        htmlayout::css::FontSizeAdjust& adjust = wanted_.request.dress.adjust;
        if (first && adjust.value == htmlayout::css::FontSizeAdjust::kFromFont) adjust.value = aspectOf(*first, adjust.metric);
        if (first) first_ = first->family();
    }
    bool empty() const { return rest_.empty() && before_.empty() && !wanted_.adjusts(); }

    gfx::FaceRef faceBefore(char32_t c) const override {
        if (before_.empty()) return nullptr;
        std::lock_guard lock(mutex_);
        for (Entry& e : before_) {
            if (!e.page->has(c)) continue;
            if (!e.face) e.face = wanted_.of(*e.page, e.name);
            if (e.face) return e.face;
        }
        return nullptr;
    }

    gfx::FaceRef faceWith(char32_t c) const override {
        std::lock_guard lock(mutex_);
        for (Entry& e : rest_) {
            if (e.page) {
                if (!e.page->has(c)) continue;
                if (!e.face) e.face = wanted_.of(*e.page, e.name);
            } else if (!e.name.empty()) {
                e.face = wanted_.installed(e.name);
                e.name.clear();
            }
            if (e.face && e.face->glyph(c) != 0) return e.face;
        }
        return wanted_.adjusts() ? systemsWith(c) : nullptr;
    }

private:
    // The system's choice for a character, in the size the others have.
    gfx::FaceRef systemsWith(char32_t c) const {
        for (const gfx::FaceRef& face : systems_)
            if (face->glyph(c) != 0) return face;
        if (std::find(nowhere_.begin(), nowhere_.end(), c) != nowhere_.end()) return nullptr;
        gfx::FaceRef face = gfx::matchCharacter(first_, wanted_.style, c, std::string(ideographsOf(wanted_.language)));
        if (!face || face->glyph(c) == 0) {
            nowhere_.push_back(c);
            return nullptr;
        }
        face = dressed(face, wanted_.request.dress, face->family(), wanted_.rules.get());
        systems_.push_back(face);
        return face;
    }

    struct Entry {
        gfx::FaceRef face;
        PageFaceRef page;
        std::string name;   // the family; of an installed one, while it is still to be looked up
    };
    Wanted wanted_;
    std::string first_;
    mutable std::mutex mutex_;
    mutable std::vector<Entry> before_, rest_;
    mutable std::vector<gfx::FaceRef> systems_;
    mutable std::vector<char32_t> nowhere_;   // characters no font has
};

}  // namespace

static gfx::FaceRef firstFace(std::string_view cssFamily, const Wanted& wanted, const FontFaceList* faces,
                              CustomFontMatch& match, std::shared_ptr<const gfx::MoreFaces>& more) {
    const gfx::FontStyle& style = wanted.style;
    gfx::FaceRef first;
    auto rest = std::make_shared<RestOfFamilies>(wanted);
    for (const std::string& name : namesIn(cssFamily)) {
        CustomFontMatch found;
        if (faces) found = matchCustomFontFace(*faces, name, style);
        const bool leads = !first;
        if (leads) {
            first = found.face ? wanted.of(*found.face->face, name) : wanted.installed(name);
            if (first && found.face) match = found;
        } else if (!found.face) {
            rest->add(name);
        }
        for (std::size_t k = 0; k <= found.others.size(); ++k) {
            if (k == found.ahead && found.face && !leads) rest->add(found.face->face, name);
            if (k == found.others.size()) break;
            if (leads && k < found.ahead) rest->addBefore(found.others[k]->face, name);
            else rest->add(found.others[k]->face, name);
        }
    }
    rest->follow(first);
    if (!rest->empty()) more = std::move(rest);
    if (first) return first;
#if !defined(_WIN32) && !defined(__APPLE__)
    // Blink/Chromium falls back to the UA default serif face (Liberation Serif
    // on Linux) when no family in the CSS list is installed, rather than
    // fontconfig's generic sans default.
    if (const char* serif = resolveGenericFamily("serif")) {
        if (auto face = installed(serif, style)) return face;
    }
#endif
    return dressed(gfx::matchDefault(style), wanted.request.dress, {}, wanted.rules.get());
}

gfx::Font resolveFont(std::string_view cssFamily, float size, gfx::FontStyle style, const FontFaceList* faces,
                      bool geometric, std::string_view features) {
    Wanted wanted{style, size, readFontRequest(features), faces ? faces->rules : nullptr, faces ? faces->language : std::string()};
    if (wanted.request.stretch != 100) wanted.style.stretch = wanted.request.stretch;
    CustomFontMatch match;
    gfx::Font font;
    font.language = wanted.language;
    font.face = firstFace(cssFamily, wanted, faces, match, font.more);
    font.size = font.face ? size * font.face->sizeAdjust() : size;
    font.mayEmbolden = !(wanted.request.unsynthesized & 1);
    font.mayLean = !(wanted.request.unsynthesized & 2);
    // (Not every system makes up what an installed family lacks.)
    const gfx::FontStyle has = font.face ? font.face->style() : style;
    const bool installedFace = !match.face;
    font.bold = font.mayEmbolden && (match.syntheticBold || (installedFace && style.weight >= 600 && has.weight < 600));
    if (font.mayLean && (match.syntheticItalic || (installedFace && style.italic && !has.italic))) font.skewX = kSyntheticSlant;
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
