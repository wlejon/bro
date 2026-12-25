// Implementation notes live in computed_style.h. Every rule below was written
// against Chromium's observed getComputedStyle output — the comments name the
// divergences from the CSSOM spec where Chrome itself diverges, because
// matching the spec and failing broparity would be the wrong trade.

#include "layout/computed_style.h"

#include "css/color.h"
#include "css/font_design.h"
#include "css/properties.h"
#include "css/math_functions.h"
#include "css/ratio.h"
#include "css/transform.h"
#include "css/value_functions.h"
#include "css/zoom.h"
#include "css/cascade.h"
#include "dom/base_select.h"
#include "dom/details_content.h"
#include "dom/document.h"
#include "dom/scroll_controls.h"
#include "layout/computed_lengths.h"
#include "layout/element_ref_adapter.h"
#include "layout/formatting_context.h"
#include "layout/shaped_text_metrics.h"
#include "util/string_utils.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace bro::layout {
namespace {

// Is this a CSS property whose computed value should be resolved to rgb()?
bool isColorProperty(const std::string& prop) {
    return prop == "color" || prop == "background-color" ||
           prop == "border-top-color" || prop == "border-right-color" ||
           prop == "border-bottom-color" || prop == "border-left-color" ||
           prop == "outline-color" || prop == "text-decoration-color" ||
           prop == "column-rule-color" || prop == "caret-color" ||
           prop == "accent-color" || prop == "text-emphasis-color" ||
           prop == "-webkit-text-stroke-color" || prop == "-webkit-text-fill-color" ||
           prop == "stop-color" || prop == "flood-color" || prop == "lighting-color";
}

// Resolve a CSS color value to rgb(r, g, b) or rgba(r, g, b, a) notation.
// Returns the original value if it's already in rgb()/rgba() form or can't be parsed.
std::string resolveColorToRgb(const std::string& value) {
    if (value.empty() || value == "transparent")
        return "rgba(0, 0, 0, 0)";
    if (value == "currentcolor" || value == "currentColor" || value == "inherit")
        return value;

    htmlayout::css::Color c;
    if (!htmlayout::css::tryParseColor(value, c))
        return value;

    // CSSOM: rgb() when opaque, rgba() with the shortest alpha that
    // round-trips the 8-bit value otherwise (%.2g printed 13/255 as 0.051).
    return util::serializeCssColor(c.r, c.g, c.b, c.a);
}

// Initial values of properties htmlayout has no entry for (it keeps a value
// only once one is declared), as Chromium reports them.
constexpr std::pair<const char*, const char*> kUntracked[] = {
    {"background-attachment", "scroll"}, {"background-position", "0% 0%"},
    {"background-position-x", "0%"}, {"background-position-y", "0%"},
    {"background-repeat", "repeat"}, {"background-size", "auto"},
    {"background-origin", "padding-box"}, {"background-clip", "border-box"},
    {"list-style-image", "none"}, {"text-emphasis-style", "none"}, {"font-kerning", "auto"},
    {"column-width", "auto"}, {"column-count", "auto"}, {"outline-style", "none"},
    {"outline-width", "medium"}, {"transition-property", "all"}, {"transition-duration", "0s"},
    {"transition-timing-function", "ease"}, {"transition-delay", "0s"},
};

// What the rules give a pseudo-element of `el`, empty when none is about it.
// ("view-transition-old(card)" is among the rules by its bare name.)
htmlayout::css::ComputedStyle matchedPseudoStyle(dom::Element* el, const std::string& name) {
    if (!el->document() || (name == "picker:select" && !dom::hasPicker(el)) || name == "scroll-marker") return {};
    auto& cascade = el->document()->cascade();
    if (!cascade.hasPseudoElementRules(name.substr(0, name.find('(')))) return {};
    auto* adapter = ElementRefAdapter::getOrCreate(el);
    if (!adapter) return {};
    auto style = cascade.resolvePseudo(*adapter, name, el->computedStyle());
    el->document()->resolveColorSchemeValues(style);
    return style;
}

std::string untrackedInitial(const std::string& prop) {
    for (const auto& [name, v] : kUntracked)
        if (prop == name) return v;
    return {};
}

// Properties whose `0` computes to `0px`.
bool isLengthProperty(const std::string& prop) {
    static const char* kLengths[] = {
        "top", "right", "bottom", "left", "margin-top", "margin-right", "margin-bottom", "margin-left",
        "padding-top", "padding-right", "padding-bottom", "padding-left", "border-top-left-radius",
        "border-top-right-radius", "border-bottom-right-radius", "border-bottom-left-radius",
        "outline-offset", "text-indent", "row-gap", "column-gap", "letter-spacing", "word-spacing",
        "min-width", "min-height", "max-width", "max-height", "flex-basis", "column-width",
    };
    for (const char* p : kLengths)
        if (prop == p) return true;
    return false;
}

// background-position keywords as the percentages they compute to
// ("center" -> "50% 50%", "right top" -> "100% 0%").
std::string backgroundPosition(const std::string& prop, const std::string& value) {
    auto pct = [](const std::string& k) -> std::string {
        if (k == "left" || k == "top") return "0%";
        if (k == "center") return "50%";
        if (k == "right" || k == "bottom") return "100%";
        if (k == "0") return "0px";
        return k;
    };
    std::string out;
    size_t start = 0;
    while (start <= value.size()) {
        size_t comma = value.find(',', start);
        std::string layer = value.substr(start, comma == std::string::npos ? std::string::npos : comma - start);
        std::vector<std::string> toks;
        size_t i = 0;
        while (i < layer.size()) {
            while (i < layer.size() && layer[i] == ' ') ++i;
            size_t j = i;
            while (j < layer.size() && layer[j] != ' ') ++j;
            if (j > i) toks.push_back(layer.substr(i, j - i));
            i = j;
        }
        std::string x = "0%", y = "0%";
        if (toks.size() == 1) {
            const std::string& t = toks[0];
            if (t == "top" || t == "bottom") { x = "50%"; y = pct(t); }
            else { x = pct(t); y = "50%"; }
        } else if (toks.size() >= 2) {
            // A vertical keyword first swaps the pair ("top right").
            if (toks[0] == "top" || toks[0] == "bottom" || toks[1] == "left" || toks[1] == "right") {
                x = pct(toks[1]);
                y = pct(toks[0]);
            } else {
                x = pct(toks[0]);
                y = pct(toks[1]);
            }
        }
        if (!out.empty()) out += ", ";
        if (prop == "background-position-x") out += x;
        else if (prop == "background-position-y") out += y;
        else out += x + " " + y;
        if (comma == std::string::npos) break;
        start = comma + 1;
    }
    return out;
}

// A longhand as laid out, the element's zoom in its lengths.
std::string longhandValue(dom::Element* el, const std::string& prop, ShapedTextMetrics* metrics, const char* pseudo,
                          const htmlayout::css::ComputedStyle& style, const htmlayout::layout::LayoutBox& usedBox);

}  // namespace

std::string computedProperty(dom::Element* el, const std::string& prop,
                             ShapedTextMetrics* metrics, const char* pseudo) {
    if (!el) return "";
    // Another document may have been styled or laid out since.
    if (const dom::Document* doc = el->document()) doc->useLengthBases();
    // ::details-content is an element, where the page styles it.
    if (pseudo && std::string_view(pseudo) == "details-content")
        if (dom::Element* box = dom::detailsContentOf(el)) return computedProperty(box, prop, metrics, nullptr);
    // As are a base select's picker and its icon.
    if (dom::Element* box = dom::hasPicker(el) ? dom::baseSelectPart(el, pseudo) : nullptr) return computedProperty(box, prop, metrics, nullptr);
    // And a scroller's buttons and markers.
    if (dom::Element* box = pseudo ? dom::scrollControlOf(el, pseudo) : nullptr) return computedProperty(box, prop, metrics, nullptr);
    // A pseudo-element the document keeps no style for (one that generates no
    // box, or is not a box) is resolved here.
    const bool styleless = pseudo && !el->hasPseudo(pseudo);
    std::optional<htmlayout::css::ComputedStyle> matched;
    if (styleless) matched = matchedPseudoStyle(el, pseudo);
    const htmlayout::css::ComputedStyle& style =
        matched ? *matched : pseudo ? el->pseudoStyle(pseudo) : el->computedStyle();
    // ::first-letter and ::first-line have no box of their own but a place in
    // the element's.
    const int part = pseudo ? dom::Element::partOf(pseudo) : 0;
    std::optional<htmlayout::layout::LayoutBox> partBox;
    if (part) {
        partBox.emplace();
        for (const auto& p : el->layoutBox().partBoxes) {
            if (p.part != part) continue;
            partBox->contentRect = p.contentRect;
            partBox->margin = p.margin;
            partBox->padding = p.padding;
            partBox->border = p.border;
        }
    }
    const htmlayout::layout::LayoutBox& usedBox = part ? *partBox : pseudo ? el->pseudoBox(pseudo) : el->layoutBox();
    const std::string_view named = pseudo ? pseudo : "";
    if (styleless && (named == "before" || named == "after")) {
        const auto declared = style.find(prop);
        const bool none = declared == style.end() || declared->second.empty();
        if (prop == "content" && (none || declared->second == "normal")) return "none";
        if (prop == "display" && (none || declared->second == "inline")) {
            // An item of a flex or grid container would be a block.
            const auto outer = el->computedStyle().find("display");
            const std::string_view d = outer != el->computedStyle().end() ? std::string_view(outer->second) : "";
            return d == "flex" || d == "inline-flex" || d == "grid" || d == "inline-grid" ? "block" : "inline";
        }
    }
    // A custom property an ancestor declared is not in this element's map; it
    // is in the set the element inherited by pointer (htmlayout ComputedStyle).
    if (htmlayout::css::ComputedStyle::isCustom(prop)) {
        const std::string* v = style.customProperty(prop);
        if (!v && styleless) v = el->computedStyle().customProperty(prop);
        return v ? *v : std::string();
    }
    {
        std::string sh;
        if (computedShorthand(el, prop, metrics, sh, pseudo)) return sh;
    }
    if (const std::string_view now = htmlayout::css::aliasedProperty(prop); !now.empty()) return computedProperty(el, std::string(now), metrics, pseudo);
    if (const std::string side = physicalLonghand(prop, style); !side.empty()) return computedProperty(el, side, metrics, pseudo);
    if (styleless && style.find(prop) == style.end() && htmlayout::css::isInherited(prop))
        return computedProperty(el, prop, metrics, nullptr);   // no rule styles it: the element's own text
    std::string value = longhandValue(el, prop, metrics, pseudo, style, usedBox);
    // Script reads lengths without the element's zoom (CSS Viewport 1).
    if (const double zoom = htmlayout::css::totalZoom(&style); zoom != 1.0 && zoom > 0.0 && prop != "zoom")
        return htmlayout::css::scaleLengths(value, 1.0 / zoom);
    return value;
}

const std::vector<std::string>& computedLonghands() {
    static const std::vector<std::string> names = [] {
        std::vector<std::string> out;
        const htmlayout::css::ComputedStyle none;
        const auto add = [&](const std::string& name) {
            if (name.starts_with("--") || !htmlayout::css::aliasedProperty(name).empty()) return;
            // The flow-relative longhands are expanded, into their physical ones.
            if (htmlayout::css::isShorthandProperty(name) && physicalLonghand(name, none).empty()) return;
            if (name == "background-position") return;
            out.push_back(name);
        };
        for (const auto& def : htmlayout::css::knownProperties()) add(def.name);
        for (const auto& [name, initial] : kUntracked) add(name);
        // By name, the prefixed ones last.
        std::sort(out.begin(), out.end(), [](const std::string& a, const std::string& b) {
            const bool pa = a[0] == '-', pb = b[0] == '-';
            return pa != pb ? pb : a < b;
        });
        out.erase(std::unique(out.begin(), out.end()), out.end());
        return out;
    }();
    return names;
}

namespace {

std::string longhandValue(dom::Element* el, const std::string& prop, ShapedTextMetrics* metrics, const char* pseudo,
                          const htmlayout::css::ComputedStyle& style, const htmlayout::layout::LayoutBox& usedBox) {
    std::string value;
    auto it = style.find(prop);
    if (it != style.end()) {
        value = it->second;
    } else {
        // Fall back to CSS initial value for known properties, then to the
        // initial values of the ones htmlayout keeps no default for.
        value = htmlayout::css::initialValue(prop);
        if (value.empty()) value = untrackedInitial(prop);
    }
    if (prop.starts_with("grid-")) {
        const auto get = [&style](const char* p) {
            auto i = style.find(p);
            return i != style.end() ? i->second : std::string();
        };
        const std::string display = get("display");
        const float fontSize = htmlayout::layout::resolveLength(get("font-size"), 16.0f, 16.0f);
        // Only a grid container's box has used tracks to report.
        static const htmlayout::layout::LayoutBox kNoBox{};
        const bool container = display == "grid" || display == "inline-grid";
        return computedGridValue(prop, value, fontSize > 0 ? fontSize : 16.0f, container ? usedBox : kNoBox);
    }
    if (std::string resolved; computedSvgValue(el, prop, value, style, pseudo, resolved)) return resolved;
    if (std::string resolved; computedTransform(el, prop, value, style, usedBox, pseudo, resolved)) return resolved;
    if (prop == "font-stretch") {
        const auto percent = htmlayout::css::fontStretchOf(value);
        if (!percent) return value;
        char text[32];
        std::snprintf(text, sizeof text, "%g%%", static_cast<double>(*percent));
        return text;
    }
    if (prop == "word-spacing" && value == "normal") return "0px";
    if (prop == "letter-spacing" && (value == "0" || value == "0px")) return "normal";
    if (prop == "text-justify" && value == "distribute") return "inter-character";
    if (prop == "letter-spacing" || prop == "word-spacing" || prop == "text-indent" || prop == "tab-size") {
        // The length among the words in px; percentages and numbers stay.
        std::string out;
        for (const std::string_view word : htmlayout::css::topLevelParts(value, ' ')) {
            if (word.empty()) continue;
            if (!out.empty()) out += ' ';
            const bool absolute = word.ends_with("px") && word.find('(') == std::string_view::npos;
            const bool dimension = std::isalpha(static_cast<unsigned char>(word.back())) &&
                                   word.find_first_of("0123456789") < 3;
            const bool lengthCalc = word.ends_with(')') && word.find('%') == std::string_view::npos;
            if (absolute || (!dimension && !lengthCalc)) {
                out += word == "0" && prop != "tab-size" ? std::string_view("0px") : word;
                continue;
            }
            const auto fsIt = style.find("font-size");
            const float fontSize = htmlayout::layout::resolveLength(fsIt != style.end() ? fsIt->second : "16px", 16.0f, 16.0f);
            char buf[32];
            std::snprintf(buf, sizeof buf, "%.6gpx", htmlayout::layout::resolveLength(std::string(word), 0.0f, fontSize));
            out += buf;
        }
        return out;
    }
    if (prop == "outline-width") {
        if (value == "thin") return "1px";
        if (value == "medium") return "3px";
        if (value == "thick") return "5px";
    }
    if (prop == "background-position" || prop == "background-position-x" || prop == "background-position-y") {
        // The axes come from background-position when only it was declared.
        if (prop != "background-position" && it == style.end()) {
            auto bp = style.find("background-position");
            if (bp != style.end()) value = bp->second;
        }
        return backgroundPosition(prop, value);
    }
    if (prop == "aspect-ratio") {
        htmlayout::css::AspectRatioValue ratio;
        return htmlayout::css::parseAspectRatioValue(value, ratio) ? htmlayout::css::aspectRatioText(ratio) : value;
    }
    // A number is written with its zero: "0.5" for ".5".
    if (value.size() > 1 && value.find_first_not_of(".0123456789", value[0] == '-' ? 1 : 0) == std::string::npos) {
        if (value[0] == '.') return "0" + value;
        if (value[0] == '-' && value[1] == '.') return "-0" + value.substr(1);
    }
    if (prop == "width" || prop == "height" || isLengthProperty(prop)) {
        // A zero length computes to 0px, and every other to px.
        if (value == "0") value = "0px";
        const auto fsIt = style.find("font-size");
        float fontSize = htmlayout::layout::resolveLength(fsIt != style.end() ? fsIt->second : "16px", 16.0f, 16.0f);
        if (fontSize <= 0) fontSize = 16.0f;
        if (prop == "top" || prop == "right" || prop == "bottom" || prop == "left")
            return computedInset(el, prop, value, style, usedBox, pseudo, fontSize);
        if ((prop == "min-width" || prop == "min-height") && (value.empty() || value == "auto"))
            return computedAutoMinimum(el, style, pseudo);
        value = absoluteLengths(value, fontSize);
        if (value == "0px" && prop != "width" && prop != "height") return value;
    }

    // line-clamp is a shorthand (htmlayout expands it into max-lines,
    // block-ellipsis and continue, which are what layout reads), so the map
    // has no entry of its own: serialize it back from the longhands.
    if (prop == "line-clamp") {
        auto get = [&](const char* p) {
            auto lit = style.find(p);
            return lit != style.end() ? lit->second : htmlayout::css::initialValue(p);
        };
        const std::string maxLines = get("max-lines");
        const std::string ellipsis = get("block-ellipsis");
        const std::string cont = get("continue");
        if (cont != "collapse" && cont != "-webkit-legacy") return "none";
        if (maxLines == "none") return ellipsis == "auto" && cont == "collapse" ? "auto" : "none";
        std::string out = maxLines;
        if (ellipsis != "auto") out += " " + ellipsis;
        if (cont == "-webkit-legacy") out += " -webkit-legacy";
        return out;
    }

    // Resolve gap shorthand from longhands if not directly present
    if (prop == "gap" && (value == "normal" || value.empty())) {
        auto rg = style.find("row-gap");
        auto cg = style.find("column-gap");
        if (rg != style.end() && cg != style.end()) {
            if (rg->second == cg->second)
                return rg->second;
            return rg->second + " " + cg->second;
        } else if (rg != style.end()) {
            return rg->second;
        } else if (cg != style.end()) {
            return cg->second;
        }
    }

    // Resolve width/height to used values from layout box (matches Chrome
    // getComputedStyle). Always pull from the layout box rather than the
    // specified value so:
    //   - `box-sizing: border-box` reports the border-box dimension
    //     (Chrome behavior; CSSOM spec is content-box but Chrome diverges).
    //   - `auto` resolves to the used pixel size.
    //   - non-replaced inline elements report the computed value, having no
    //     used one.
    if (prop == "width" || prop == "height") {
        // SVG geometry presentation attributes: SVG2 makes width/height on
        // shapes (rect, image, use, foreignObject…) real CSS geometry
        // properties, and Chromium's getComputedStyle reports them as px
        // lengths sourced from the attribute. bro paints SVG subtrees with its
        // SVG traversal — the children have no layout boxes — so resolve straight
        // from the attribute for any element inside an <svg>.
        {
            bool insideSvg = false;
            for (auto* p = pseudo ? nullptr : el->parentElement(); p; p = p->parentElement()) {
                const std::string& t = p->tagName();
                if (t == "svg" || t == "SVG") { insideSvg = true; break; }
            }
            if (insideSvg) {
                // Author CSS beats the presentation attribute in the
                // cascade; only fall back to the attribute when the
                // cascade left the property at its initial value.
                if (!value.empty() && value != "auto") return value;
                // width/height are geometry properties only on the shapes
                // SVG2 lists (rect, image, use, foreignObject, nested svg).
                // On pattern/mask/filter/gradient/… the attribute is plain
                // data, and Chromium reports the CSS initial value.
                std::string lt = el->tagName();
                for (auto& c : lt) c = static_cast<char>(std::tolower(
                    static_cast<unsigned char>(c)));
                if (lt != "rect" && lt != "image" && lt != "use" &&
                    lt != "foreignobject" && lt != "svg") {
                    return value.empty() ? std::string("auto") : value;
                }
                const std::string& attr = el->getAttribute(prop);
                if (!attr.empty()) {
                    char* end = nullptr;
                    double n = std::strtod(attr.c_str(), &end);
                    if (end != attr.c_str() &&
                        (*end == '\0' || std::string_view(end) == "px")) {
                        char buf[32];
                        snprintf(buf, sizeof(buf), "%.6gpx", n);
                        return buf;
                    }
                    // Non-px units (%, em…): report the attribute as
                    // specified — no SVG viewport resolution here.
                    return attr;
                }
                // No geometry attribute: the property's initial value.
                return value.empty() ? std::string("auto") : value;
            }
        }
        auto dIt = style.find("display");
        std::string disp = (dIt != style.end()) ? dIt->second : "inline";
        const std::string& tag = el->tagName();
        bool isReplaced = !pseudo && (
            tag == "img" || tag == "IMG" ||
            tag == "video" || tag == "VIDEO" ||
            tag == "canvas" || tag == "CANVAS" ||
            dom::Element::isFrameHostTag(tag) ||
            tag == "terminal" || tag == "TERMINAL" ||
            tag == "input" || tag == "INPUT" ||
            tag == "embed" || tag == "EMBED" ||
            tag == "object" || tag == "OBJECT" ||
            tag == "svg" || tag == "SVG");
        // A non-replaced inline box has no width or height to use, and an
        // element without a box (its own display or an ancestor's) none at
        // all: the computed value, not a laid-out (zero) used one.
        // Same for <select> descendants (<option>/<optgroup>), which live in
        // the popup rather than generating a document layout box.
        if ((disp == "inline" && !isReplaced) || !generatesBox(el, pseudo)) {
            return value.empty() ? std::string("auto") : value;
        }
        for (auto* p = el->parentElement(); p; p = p->parentElement()) {
            const std::string& pt = p->tagName();
            if ((pt == "select" || pt == "SELECT") && !dom::isBaseSelect(p)) {
                return value.empty() ? std::string("auto") : value;
            }
        }
        const auto& box = usedBox;
        float v = (prop == "width")
            ? box.contentRect.width
            : box.contentRect.height;
        // For border-box, include padding + border on the relevant axis so
        // getComputedStyle reflects the box-sizing-aware dimension Chrome
        // exposes (and that broparity expects).
        auto bsIt = style.find("box-sizing");
        if (bsIt != style.end() && bsIt->second == "border-box") {
            if (prop == "width")
                v += box.padding.left + box.padding.right
                   + box.border.left + box.border.right;
            else
                v += box.padding.top + box.padding.bottom
                   + box.border.top + box.border.bottom;
        }
        if (v >= 0) {
            char buf[32];
            snprintf(buf, sizeof(buf), "%.6gpx", v);
            return buf;
        }
    }

    // Resolve padding-* and margin-* to pixel values when the specified value
    // is `auto` or a percentage. Chrome reports these as resolved px while
    // length values stay as specified (so margin-collapse adjustments don't
    // leak into getComputedStyle output).
    if (prop == "padding-top" || prop == "padding-right" ||
        prop == "padding-bottom" || prop == "padding-left" ||
        prop == "margin-top" || prop == "margin-right" ||
        prop == "margin-bottom" || prop == "margin-left") {
        bool isPct = !value.empty() && value.back() == '%';
        bool isAuto = value == "auto";
        // calc() computes to a resolved px length too (Chromium reports
        // e.g. `margin-left: calc(10px - 30px)` as "-20px").
        bool isCalc = value.rfind("calc(", 0) == 0;
        if ((isPct || isAuto || isCalc) && generatesBox(el, pseudo)) {
            const auto& box = usedBox;
            float v = 0;
            if (prop == "padding-top")    v = box.padding.top;
            else if (prop == "padding-right")  v = box.padding.right;
            else if (prop == "padding-bottom") v = box.padding.bottom;
            else if (prop == "padding-left")   v = box.padding.left;
            else if (prop == "margin-top")     v = box.margin.top;
            else if (prop == "margin-right")   v = box.margin.right;
            else if (prop == "margin-bottom")  v = box.margin.bottom;
            else if (prop == "margin-left")    v = box.margin.left;
            char buf[32];
            snprintf(buf, sizeof(buf), "%.6gpx", v);
            return buf;
        }
    }

    // Resolve line-height to used px value (matches browser getComputedStyle behavior).
    // Per CSSOM, the resolved value of line-height is the used value in px,
    // except for "normal" which serializes as "normal".
    if (prop == "line-height" && !value.empty() && value != "normal") {
        // Get font-size from the same computed style (may itself need resolution)
        std::string fs;
        auto fsIt = style.find("font-size");
        if (fsIt != style.end()) fs = fsIt->second;
        float fontSize = htmlayout::layout::resolveLength(fs, 16.0f, 16.0f);
        if (fontSize <= 0) fontSize = 16.0f;

        ShapedTextMetrics* tm = metrics;

        std::string ff, fw;
        auto ffIt = style.find("font-family");
        if (ffIt != style.end()) ff = ffIt->second;
        auto fwIt = style.find("font-weight");
        if (fwIt != style.end()) fw = fwIt->second;

        float lh = tm
            ? htmlayout::layout::resolveLineHeight(value, fontSize, ff, fw, *tm)
            : htmlayout::layout::resolveLineHeight(value, fontSize);
        if (lh > 0) {
            char buf[32];
            std::snprintf(buf, sizeof(buf), "%.4gpx", lh);
            return buf;
        }
    }

    // Resolve colors to rgb() notation (matches browser getComputedStyle behavior).
    // `currentcolor` (the initial value of the border, outline, decoration and
    // rule colours) resolves to the element's own `color`, as Chrome reports it;
    // so does caret-color's `auto`.
    if ((prop == "fill" || prop == "stroke") && !value.empty() && value != "none") {
        // What comes after a url() is a colour too, or none.
        size_t at = 0;
        if (value.starts_with("url(")) {
            const size_t quoted = value.size() > 4 && (value[4] == '"' || value[4] == '\'') ? value.find(value[4], 5) : 4;
            const size_t close = quoted == std::string::npos ? std::string::npos : value.find(')', quoted);
            at = close == std::string::npos ? close : value.find_first_not_of(' ', close + 1);
        }
        if (at != std::string::npos) {
            std::string color = value.substr(at);
            if (util::toLower(color) == "currentcolor")
                if (const auto own = style.find("color"); own != style.end()) color = own->second;
            if (color != "none") value = value.substr(0, at) + resolveColorToRgb(color);
        }
    }
    if (isColorProperty(prop)) {
        std::string lower = value;
        for (auto& ch : lower) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
        // No value at all (a property htmlayout keeps no initial for) means its
        // initial value, which for every colour here but these two is currentcolor.
        const bool emptyIsCurrent = lower.empty() && prop != "color" && prop != "background-color" &&
                                    prop != "accent-color";
        if (prop != "color" && (emptyIsCurrent || lower == "currentcolor" ||
                                (prop == "caret-color" && lower == "auto"))) {
            auto cIt = style.find("color");
            if (cIt != style.end()) value = cIt->second;
        }
        value = resolveColorToRgb(value);
    }

    // Resolve font-weight keywords to numeric (matches Chrome)
    if (prop == "font-weight") {
        if (value == "normal") return "400";
        if (value == "bold") return "700";
    }

    // Resolve border-width to 0px when border-style is none
    if ((prop == "border-top-width" || prop == "border-right-width" ||
         prop == "border-bottom-width" || prop == "border-left-width") &&
        (value == "medium" || value == "thin" || value == "thick")) {
        // Check if the corresponding border-style is none
        std::string sideProp = prop.substr(0, prop.rfind("-width")) + "-style";
        auto sit = style.find(sideProp);
        std::string borderStyle = (sit != style.end()) ? sit->second : "none";
        if (borderStyle == "none" || borderStyle == "hidden")
            return "0px";
    }

    return value;
}

}  // namespace
}  // namespace bro::layout
