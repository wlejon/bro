// Implementation notes live in computed_style.h. Every rule below was written
// against Chromium's observed getComputedStyle output — the comments name the
// divergences from the CSSOM spec where Chrome itself diverges, because
// matching the spec and failing broparity would be the wrong trade.

#include "layout/computed_style.h"

#include "css/color.h"
#include "css/properties.h"
#include "css/transform.h"
#include "layout/formatting_context.h"
#include "layout/shaped_text_metrics.h"
#include "util/string_utils.h"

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
std::string untrackedInitial(const std::string& prop) {
    static const std::pair<const char*, const char*> kInitial[] = {
        {"background-attachment", "scroll"}, {"background-position", "0% 0%"},
        {"background-position-x", "0%"}, {"background-position-y", "0%"},
        {"background-repeat", "repeat"}, {"background-size", "auto"},
        {"background-origin", "padding-box"}, {"background-clip", "border-box"},
        {"list-style-image", "none"}, {"text-emphasis-style", "none"}, {"font-kerning", "auto"},
        {"font-optical-sizing", "auto"}, {"font-size-adjust", "none"}, {"font-variant", "normal"},
        {"font-variant-ligatures", "normal"}, {"font-variant-east-asian", "normal"},
        {"font-variant-alternates", "normal"}, {"font-variant-position", "normal"},
        {"column-width", "auto"}, {"column-count", "auto"}, {"outline-style", "none"},
        {"outline-width", "medium"}, {"transition-property", "all"}, {"transition-duration", "0s"},
        {"transition-timing-function", "ease"}, {"transition-delay", "0s"},
    };
    for (const auto& [name, v] : kInitial)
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

// The matrix is float: cos(90deg) comes out -4.37114e-08 where Chromium's
// double gives 6.12323e-17. Both are rounding noise; it prints as 0.
std::string matrixNumber(float v) {
    if (std::fabs(v) < 1e-6f) v = 0.0f;  // and no "-0"
    char buf[32];
    std::snprintf(buf, sizeof buf, "%g", static_cast<double>(v));
    return buf;
}

std::string resolvedTransform(const htmlayout::layout::LayoutBox& box, const std::string& value) {
    const float w = box.contentRect.width + box.padding.left + box.padding.right + box.border.left + box.border.right;
    const float h = box.contentRect.height + box.padding.top + box.padding.bottom + box.border.top + box.border.bottom;
    const htmlayout::css::Matrix3D m = htmlayout::css::parseTransform3D(value, w, h);
    const float* a = m.m;
    const bool flat = a[2] == 0 && a[3] == 0 && a[6] == 0 && a[7] == 0 && a[8] == 0 && a[9] == 0 &&
                      a[10] == 1 && a[11] == 0 && a[14] == 0 && a[15] == 1;
    std::string out;
    if (flat) {
        const float six[6] = {a[0], a[1], a[4], a[5], a[12], a[13]};
        out = "matrix(";
        for (int i = 0; i < 6; ++i) out += (i ? ", " : "") + matrixNumber(six[i]);
    } else {
        out = "matrix3d(";
        for (int i = 0; i < 16; ++i) out += (i ? ", " : "") + matrixNumber(a[i]);
    }
    return out + ")";
}

}  // namespace

std::string computedProperty(dom::Element* el, const std::string& prop,
                             ShapedTextMetrics* metrics, const char* pseudo) {
    if (!el) return "";
    auto& style = pseudo ? el->pseudoStyle(pseudo) : el->computedStyle();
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
    if (pseudo && prop == "content" && !el->hasPseudo(pseudo)) return "none";
    // A custom property an ancestor declared is not in this element's map; it
    // is in the set the element inherited by pointer (htmlayout ComputedStyle).
    if (htmlayout::css::ComputedStyle::isCustom(prop)) {
        const std::string* v = style.customProperty(prop);
        return v ? *v : std::string();
    }
    {
        std::string sh;
        if (computedShorthand(el, prop, metrics, sh, pseudo)) return sh;
    }
    if (const std::string_view now = htmlayout::css::aliasedProperty(prop); !now.empty()) return computedProperty(el, std::string(now), metrics, pseudo);
    std::string value;
    auto it = style.find(prop);
    if (it != style.end()) {
        value = it->second;
    } else if (part && !el->hasPseudo(pseudo) && htmlayout::css::isInherited(prop)) {
        return computedProperty(el, prop, metrics, nullptr);   // no rule styles it: the element's own text
    } else {
        // Fall back to CSS initial value for known properties, then to the
        // initial values of the ones htmlayout keeps no default for.
        value = htmlayout::css::initialValue(prop);
        if (value.empty()) value = untrackedInitial(prop);
    }
    // transform resolves to the matrix it amounts to (CSS Transforms:
    // matrix() for a 2D one, matrix3d() otherwise), percentages against the
    // border box, numbers as Chromium prints them.
    if (prop == "transform" && !value.empty() && value != "none") return resolvedTransform(usedBox, value);
    if (prop == "font-stretch" && value == "normal") return "100%";
    if (prop == "word-spacing" && value == "normal") return "0px";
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
    // A number is written with its zero: "0.5" for ".5".
    if (value.size() > 1 && value.find_first_not_of(".0123456789", value[0] == '-' ? 1 : 0) == std::string::npos) {
        if (value[0] == '.') return "0" + value;
        if (value[0] == '-' && value[1] == '.') return "-0" + value.substr(1);
    }
    // A zero length computes to 0px.
    if (value == "0" && isLengthProperty(prop)) return "0px";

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
    //   - non-replaced inline elements still report "auto" since they have no
    //     CSS-meaningful width/height.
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
        if (disp == "inline" && !isReplaced) {
            return "auto";
        }
        // display:none / display:contents — no box is generated, so Chrome
        // returns the specified value, not a laid-out (zero) used value.
        // Same for <select> descendants (<option>/<optgroup>), which live in
        // the popup rather than generating a document layout box.
        if (disp == "none" || disp == "contents") {
            return value.empty() ? std::string("auto") : value;
        }
        for (auto* p = el->parentElement(); p; p = p->parentElement()) {
            const std::string& pt = p->tagName();
            if (pt == "select" || pt == "SELECT") {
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
        if (isPct || isAuto || isCalc) {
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
        // Absolutize font-relative and absolute-unit lengths (em, rem, pt…)
        // to px: the computed value of a margin/padding <length> is always
        // absolute (Chromium reports e.g. `margin: 1em` as "16px").
        bool endsPx = value.size() > 2 &&
            value.compare(value.size() - 2, 2, "px") == 0;
        bool hasAlphaUnit = !value.empty() &&
            std::isalpha(static_cast<unsigned char>(value.back()));
        if (hasAlphaUnit && !endsPx) {
            std::string fs;
            auto fsIt = style.find("font-size");
            if (fsIt != style.end()) fs = fsIt->second;
            float fontSize = htmlayout::layout::resolveLength(fs, 16.0f, 16.0f);
            if (fontSize <= 0) fontSize = 16.0f;
            float v = htmlayout::layout::resolveLength(value, 0.0f, fontSize);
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
    if ((prop == "fill" || prop == "stroke") && !value.empty() && value != "none" && value.find("url(") == std::string::npos)
        value = resolveColorToRgb(value);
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
}  // namespace bro::layout
