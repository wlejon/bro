#include "render/font_request.h"

#include <cstdlib>
#include <string>

namespace bro::render {

namespace {

enum class Entry { None, Synthesis, Width, Optical, Axes, Alternates, Adjust, Palette };

Entry entryOf(std::string_view entry) {
    const std::string_view name = entry.substr(0, 4);
    return name == "syn="   ? Entry::Synthesis
           : name == "wid=" ? Entry::Width
           : name == "opt=" ? Entry::Optical
           : name == "var=" ? Entry::Axes
           : name == "alt=" ? Entry::Alternates
           : name == "adj=" ? Entry::Adjust
           : name == "pal=" ? Entry::Palette
                            : Entry::None;
}

template <class Each>
void forEachEntry(std::string_view list, Each&& each) {
    for (std::size_t at = 0; at < list.size();) {
        const std::size_t comma = list.find(',', at);
        const std::size_t end = comma == std::string_view::npos ? list.size() : comma;
        each(at, list.substr(at, end - at));
        at = end + 1;
    }
}

} // namespace

std::string_view fontRequestIn(std::string_view cssFeatures) {
    std::size_t from = std::string_view::npos, to = 0;   // they stand together
    forEachEntry(cssFeatures, [&](std::size_t at, std::string_view entry) {
        if (entryOf(entry) == Entry::None) return;
        if (from == std::string_view::npos) from = at;
        to = at + entry.size();
    });
    return from == std::string_view::npos ? std::string_view{} : cssFeatures.substr(from, to - from);
}

FontRequest readFontRequest(std::string_view cssFeatures) {
    FontRequest out;
    forEachEntry(cssFeatures, [&](std::size_t, std::string_view entry) {
        const Entry what = entryOf(entry);
        if (what == Entry::None) return;
        const std::string value(entry.substr(4));
        if (what == Entry::Synthesis) out.unsynthesized = std::atoi(value.c_str());
        else if (what == Entry::Width) out.stretch = std::strtof(value.c_str(), nullptr);
        else if (what == Entry::Optical) out.opticalSizing = value != "0";
        else if (what == Entry::Axes) out.axes = htmlayout::css::fontAxesFrom(value);
        else if (what == Entry::Alternates) out.dress.alternates = value;
        else if (what == Entry::Adjust) out.dress.adjust = htmlayout::css::fontSizeAdjustFrom(value);
        else out.dress.palette = value;
    });
    return out;
}

bool readFontSlant(std::string_view cssFeatures) {
    bool out = false;
    forEachEntry(cssFeatures, [&](std::size_t, std::string_view entry) { out = out || entry == "ita=1"; });
    return out;
}

} // namespace bro::render
