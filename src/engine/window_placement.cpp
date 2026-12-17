#include "engine/window_placement.h"

#include "engine/settings.h"

#include <cstdio>

namespace bro::engine {

void defineWindowDefaults(Settings& settings)
{
    settings.defineEngineDefaults({
        {"window.remember", "true"},
        {"window.placement", ""},   // each app's own: "x,y,w,h,max"
        {"window.onTop", "app"},    // app, always, never
    });
}

std::string placementText(const WindowPlacement& p)
{
    char buf[96];
    std::snprintf(buf, sizeof(buf), "%d,%d,%d,%d,%d", p.x, p.y, p.width, p.height, p.maximized ? 1 : 0);
    return buf;
}

WindowPlacement parsePlacement(const std::string& text)
{
    WindowPlacement p;
    int max = 0;
    if (std::sscanf(text.c_str(), "%d,%d,%d,%d,%d", &p.x, &p.y, &p.width, &p.height, &max) == 5 &&
        p.width >= 100 && p.height >= 60 && p.width <= 32768 && p.height <= 32768) {
        p.maximized = max != 0;
        p.valid = true;
    }
    return p;
}

WindowPlacement readWindowPlacement(const Settings& s)
{
    // An app with no id has no layer of its own to keep it in (keepWindowPlacement).
    if (!s.perApp() || s.getString("window.remember") != "true") return {};
    return parsePlacement(s.getString("window.placement"));
}

WindowPlacement currentPlacement(platform::Window& w)
{
    WindowPlacement p;
    p.maximized = w.isMaximized();
    // A maximized window keeps the size it goes back to, not the screen's.
    if (p.maximized) w.restore();
    w.getPosition(p.x, p.y);
    w.getSize(p.width, p.height);
    p.valid = p.width > 0 && p.height > 0;
    return p;
}

int windowOnTop(const Settings& s)
{
    const std::string v = s.getString("window.onTop");
    return v == "always" ? 1 : v == "never" ? 0 : -1;
}

} // namespace bro::engine
