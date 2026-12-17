#include "engine/viewer_style.h"

#include "engine/settings.h"

#include <algorithm>
#include <cctype>
#include <chrono>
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
    {"appearance.accent", ""},
    {"appearance.focusRing", "app"},
    {"appearance.focusRing.color", ""},
    {"appearance.animationSpeed", "1"},
    {"time.speed", "1"},
    {"captions.show", "false"},
    {"captions.sounds", "true"},
    {"captions.size", "1"},
    {"captions.background", "0.75"},
    {"captions.position", "bottom"},
    {"captions.indicators", "false"},
    {"attention.backgroundVolume", "1"},
    {"attention.pauseInBackground", "false"},
    {"attention.flash", "allow"},
    {"attention.notifications", "all"},
    {"attention.quiet", "false"},
    {"attention.quietUntil", "0"},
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

// A colour a setting names, if it is a plain one (#hex or a name): nothing
// else reaches the generated sheet.
std::string cssColorOrEmpty(const std::string& v)
{
    if (v.empty() || v.size() > 32) return {};
    for (char c : v)
        if (!std::isalnum(static_cast<unsigned char>(c)) && c != '#') return {};
    return v;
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

float backgroundVolume(const Settings& s) { return num(s, "attention.backgroundVolume", 1, 0, 1); }
bool pauseInBackground(const Settings& s) { return s.getString("attention.pauseInBackground") == "true"; }
bool attentionFlashAllowed(const Settings& s) { return s.getString("attention.flash") != "never" && !attentionQuiet(s); }

bool attentionQuiet(const Settings& s)
{
    if (s.getString("attention.quiet") != "true") return false;
    const double until = std::atof(s.getString("attention.quietUntil").c_str());
    if (until <= 0) return true;
    const double now = static_cast<double>(std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::system_clock::now().time_since_epoch()).count());
    return now < until;
}

bool notificationsAllowed(const Settings& s) { return s.getString("attention.notifications") != "off" && !attentionQuiet(s); }
bool notificationsSilent(const Settings& s) { return s.getString("attention.notifications") == "silent"; }
bool beepAllowed(const Settings& s) { return s.getString("attention.notifications") == "all" && !attentionQuiet(s); }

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

    u.accent = cssColorOrEmpty(s.getString("appearance.accent"));
    // A focus ring the page cannot hide (its outline: none loses to the
    // user origin's !important), in the ring's colour, else the accent.
    const std::string ring = s.getString("appearance.focusRing");
    if (ring == "visible" || ring == "strong") {
        std::string colour = cssColorOrEmpty(s.getString("appearance.focusRing.color"));
        if (colour.empty()) colour = "AccentColor";
        const bool strong = ring == "strong";
        p.userCss = std::string(":focus-visible { outline: ") + (strong ? "4px" : "2px") + " solid " + colour +
                    " !important; outline-offset: " + (strong ? "3px" : "2px") + " !important; }";
    }
    // Animation speed: 0 finishes CSS animations at once; 2 is twice as fast.
    const float speed = num(s, "appearance.animationSpeed", 1, 0, 4);
    p.animationScale = speed <= 0.01f ? 0.0f : 1.0f / speed;
    // Under forced colours a page that asks sees the palette's contrast
    // (CSS Media Queries 5: a forced palette is a contrast preference).
    if (p.forcedColors && p.contrast == "no-preference") p.contrast = high ? "more" : "custom";
    return p;
}

} // namespace bro::engine
