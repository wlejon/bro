#include "engine/viewer_style.h"

#include "engine/settings.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>

namespace bro::engine {

namespace {

constexpr std::pair<const char*, const char*> kKeys[] = {
    {"text.scale", "1"},
    {"text.minSize", "0"},
    {"text.font", ""},
    {"text.lineHeight", "0"},
    {"text.letterSpacing", "0"},
    {"text.wordSpacing", "0"},
    {"text.paragraphSpacing", "0"},
    {"appearance.contrast", "no-preference"},
    {"appearance.forcedColors", "off"},
    {"appearance.forcedColors.background", "#000000"},
    {"appearance.forcedColors.text", "#ffffff"},
    {"appearance.forcedColors.link", "#ffff00"},
    {"appearance.forcedColors.button", "#000000"},
    {"appearance.forcedColors.buttonText", "#ffffff"},
    {"appearance.forcedColors.highlight", "#1aebff"},
    {"appearance.reduceTransparency", "false"},
    {"time.speed", "1"},
};

struct Palette {
    const char* name;
    const char* canvas;
    const char* text;
    const char* link;
    const char* button;
    const char* buttonText;
    const char* highlight;
    bool high;   // high contrast: pages see (prefers-contrast: more)
};

// Named palettes for forced colours (the viewer's own is "custom").
constexpr Palette kPalettes[] = {
    {"dark", "#000000", "#ffffff", "#ffff00", "#000000", "#ffffff", "#1aebff", true},
    {"light", "#ffffff", "#000000", "#00009f", "#ffffff", "#000000", "#37006e", true},
    {"deep", "#202020", "#ffffff", "#75e9fc", "#202020", "#ffffff", "#8ee3f0", false},
    {"warm", "#fffaef", "#3d3d3d", "#1c5e75", "#fffaef", "#202020", "#903909", false},
};

float num(const Settings& s, const char* key, float fallback, float lo, float hi)
{
    const std::string t = s.getString(key);
    char* end = nullptr;
    const double d = t.empty() ? 0.0 : std::strtod(t.c_str(), &end);
    if (t.empty() || end == t.c_str() || !std::isfinite(d)) return fallback;
    return std::clamp(static_cast<float>(d), lo, hi);
}

} // namespace

void defineViewerStyleDefaults(Settings& settings)
{
    std::vector<std::pair<std::string, std::string>> defs;
    for (const auto& [k, v] : kKeys) defs.emplace_back(k, v);
    settings.defineEngineDefaults(defs);
}

double viewerSpeed(const Settings& s)
{
    return num(s, "time.speed", 1, 0.1f, 4);
}

dom::ViewerPrefs readViewerPrefs(const Settings& s, bool reducedMotion)
{
    dom::ViewerPrefs p;
    p.reducedMotion = reducedMotion;
    auto& u = p.userStyle;
    u.textScale = num(s, "text.scale", 1, 0.5f, 3);
    u.minFontPx = num(s, "text.minSize", 0, 0, 48);
    u.fontFamily = s.getString("text.font");
    u.lineHeight = num(s, "text.lineHeight", 0, 0, 3);
    u.letterSpacingEm = num(s, "text.letterSpacing", 0, 0, 0.5f);
    u.wordSpacingEm = num(s, "text.wordSpacing", 0, 0, 1);
    u.paragraphSpacingEm = num(s, "text.paragraphSpacing", 0, 0, 4);

    const std::string contrast = s.getString("appearance.contrast");
    p.contrast = contrast == "more" || contrast == "less" ? contrast : "no-preference";
    p.reducedTransparency = s.getString("appearance.reduceTransparency") == "true";

    const std::string forced = s.getString("appearance.forcedColors");
    bool high = false;
    if (forced == "custom") {
        u.forcedColors = true;
        u.canvas = s.getString("appearance.forcedColors.background");
        u.canvasText = s.getString("appearance.forcedColors.text");
        u.linkText = s.getString("appearance.forcedColors.link");
        u.buttonFace = s.getString("appearance.forcedColors.button");
        u.buttonText = s.getString("appearance.forcedColors.buttonText");
        u.highlight = s.getString("appearance.forcedColors.highlight");
    } else {
        for (const auto& pal : kPalettes) {
            if (forced != pal.name) continue;
            u.forcedColors = true;
            u.canvas = pal.canvas;
            u.canvasText = pal.text;
            u.linkText = pal.link;
            u.buttonFace = pal.button;
            u.buttonText = pal.buttonText;
            u.highlight = pal.highlight;
            high = pal.high;
        }
    }
    p.forcedColors = u.forcedColors;
    // Under forced colours a page that asks sees the palette's contrast
    // (CSS Media Queries 5: a forced palette is a contrast preference).
    if (p.forcedColors && p.contrast == "no-preference") p.contrast = high ? "more" : "custom";
    return p;
}

} // namespace bro::engine
