#include "layout/svg_common.h"
#include "dom/document.h"
#include "dom/element.h"
#include "dom/svg_animation.h"
#include "layout/draw_traversal.h"   // DrawTraversal::tryParseColor

#include "gfx/path.h"

#include <css/length.h>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <mutex>
#include <utility>

namespace bro::layout::svgcommon {

std::string lower(std::string_view s) {
    std::string out(s);
    std::transform(out.begin(), out.end(), out.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return out;
}

const std::string& attrOf(const dom::Element* el, const char* name) {
    if (const dom::Document* doc = el->document(); doc && doc->svgAnimations())
        if (const std::string* animated = doc->svgAnimations()->attribute(el, name)) return *animated;
    const std::string& v = el->getAttribute(name);
    if (!v.empty()) return v;
    return el->getAttribute(lower(name));
}

namespace {

const std::string* rawStyle(const dom::Element* el, const char* prop) {
    const auto& cs = el->computedStyle();
    auto it = cs.find(prop);
    return it != cs.end() && !it->second.empty() ? &it->second : nullptr;
}

float fontSizeOf(const dom::Element* el) {
    const std::string* v = el ? rawStyle(el, "font-size") : nullptr;
    const float f = v ? std::strtof(v->c_str(), nullptr) : 0.0f;
    return f > 0 ? f : 16.0f;
}

// SVG 2's geometry properties, which a sheet can set on these elements.
bool isGeometryProperty(const dom::Element* el, std::string_view name) {
    static constexpr std::string_view kNames[] = {"x", "y", "width", "height", "cx", "cy", "r", "rx", "ry"};
    if (std::find(std::begin(kNames), std::end(kNames), name) == std::end(kNames)) return false;
    static constexpr std::string_view kTags[] = {"rect", "circle", "ellipse", "image", "svg", "use", "foreignobject"};
    const std::string tag = lower(el->tagName());
    return std::find(std::begin(kTags), std::end(kTags), tag) != std::end(kTags);
}

const std::string& lengthText(const dom::Element* el, const char* name) {
    if (const std::string* styled = rawStyle(el, name); styled && *styled != "auto" && isGeometryProperty(el, name)) {
        const dom::Document* doc = el->document();
        const bool animated = doc && doc->svgAnimations() && doc->svgAnimations()->attribute(el, name);
        if (!animated) return *styled;
    }
    return attrOf(el, name);
}

}  // namespace

float lengthOf(const std::string& v, const dom::Element* el, float refSize, float fallback) {
    if (v.empty()) return fallback;
    char* end = nullptr;
    const float f = std::strtof(v.c_str(), &end);
    if (end == v.c_str()) {
        if (!htmlayout::css::isLengthMathFunction(v)) return fallback;
        const float px = htmlayout::css::evalLengthCalc(v, refSize, fontSizeOf(el));
        return std::isfinite(px) ? px : fallback;
    }
    if (!std::isfinite(f)) return fallback;
    while (*end && std::isspace(static_cast<unsigned char>(*end))) ++end;
    if (!*end) return f;
    if (*end == '%') return refSize > 0.0f ? f * 0.01f * refSize : f;
    std::string unit = lower(end);
    while (!unit.empty() && std::isspace(static_cast<unsigned char>(unit.back()))) unit.pop_back();
    if (unit == "px") return f;
    if (unit == "em") return f * fontSizeOf(el);
    if (unit == "ex" || unit == "ch") return f * fontSizeOf(el) * 0.5f;
    if (unit == "rem") {
        const dom::Document* doc = el ? el->document() : nullptr;
        return f * fontSizeOf(doc ? doc->documentElement() : nullptr);
    }
    if (unit == "pt") return f * 96.0f / 72.0f;
    if (unit == "pc") return f * 16.0f;
    if (unit == "in") return f * 96.0f;
    if (unit == "cm") return f * 96.0f / 2.54f;
    if (unit == "mm") return f * 96.0f / 25.4f;
    if (unit == "q") return f * 96.0f / 101.6f;
    if (unit == "vw" || unit == "vh" || unit == "vmin" || unit == "vmax" || unit == "lh" || unit == "rlh")
        return htmlayout::css::resolveSingleLength(v, refSize, fontSizeOf(el));
    return f;
}

float attrFloat(const dom::Element* el, const char* name, float fallback) {
    return lengthOf(lengthText(el, name), el, 0.0f, fallback);
}

float attrLength(const dom::Element* el, const char* name, float refSize, float fallback) {
    return lengthOf(lengthText(el, name), el, refSize, fallback);
}

std::vector<float> parseNumberList(const std::string& s) {
    std::vector<float> out;
    const char* p = s.c_str();
    while (*p) {
        while (*p && (std::isspace(static_cast<unsigned char>(*p)) || *p == ',')) ++p;
        if (!*p) break;
        char* end = nullptr;
        float f = std::strtof(p, &end);
        if (end == p || !std::isfinite(f)) break;
        out.push_back(f);
        p = end;
    }
    return out;
}

bool isNonRendered(const std::string& tag) {
    static const char* kTags[] = {
        "defs", "symbol", "clippath", "mask", "marker", "pattern",
        "lineargradient", "radialgradient", "stop", "filter",
        "metadata", "title", "desc", "style", "script", "view",
    };
    for (const char* t : kTags)
        if (tag == t) return true;
    return tag.rfind("fe", 0) == 0; // feGaussianBlur, feOffset, ...
}

bool notRendered(const dom::Element* el) {
    for (; el; el = el->parentElement()) {
        if (el->ns() == dom::Element::Namespace::SVG && isNonRendered(lower(el->tagName()))) return true;
        const auto it = el->computedStyle().find("display");
        if (it != el->computedStyle().end() && it->second == "none") return true;
    }
    return false;
}

gfx::Matrix parseTransformList(const std::string& s) {
    gfx::Matrix total;
    const char* p = s.c_str();
    while (*p) {
        while (*p && !std::isalpha(static_cast<unsigned char>(*p))) ++p;
        if (!*p) break;
        const char* nameStart = p;
        while (*p && std::isalpha(static_cast<unsigned char>(*p))) ++p;
        std::string name = lower(std::string_view(nameStart, static_cast<size_t>(p - nameStart)));
        while (*p && *p != '(') ++p;
        if (!*p) break;
        ++p; // past '('
        const char* argStart = p;
        while (*p && *p != ')') ++p;
        std::vector<float> a = parseNumberList(std::string(argStart, static_cast<size_t>(p - argStart)));
        if (*p) ++p; // past ')'

        gfx::Matrix m;
        if (name == "translate" && !a.empty()) {
            m = gfx::Matrix::translate(a[0], a.size() > 1 ? a[1] : 0.0f);
        } else if (name == "scale" && !a.empty()) {
            m = gfx::Matrix::scale(a[0], a.size() > 1 ? a[1] : a[0]);
        } else if (name == "rotate" && !a.empty()) {
            if (a.size() >= 3) m = gfx::Matrix::translate(a[1], a[2]) * gfx::Matrix::rotate(a[0] * 0.017453292519943295f) * gfx::Matrix::translate(-a[1], -a[2]);
            else               m = gfx::Matrix::rotate(a[0] * 0.017453292519943295f);
        } else if (name == "skewx" && !a.empty()) {
            m.c = std::tan(a[0] * 3.14159265358979323846f / 180.0f);
        } else if (name == "skewy" && !a.empty()) {
            m.b = std::tan(a[0] * 3.14159265358979323846f / 180.0f);
        } else if (name == "matrix" && a.size() >= 6) {
            m = gfx::Matrix{a[0], a[1], a[2], a[3], a[4], a[5]};
        }
        total = total * m;
    }
    return total;
}

gfx::Matrix viewportMatrix(float vpW, float vpH,
                        const std::string& viewBox, const std::string& par) {
    if (viewBox.empty() || vpW <= 0 || vpH <= 0) return gfx::Matrix{};
    std::vector<float> vb = parseNumberList(viewBox);
    if (vb.size() < 4 || vb[2] <= 0 || vb[3] <= 0) return gfx::Matrix{};

    std::string align = "xmidymid";
    bool slice = false;
    {
        std::vector<std::string> toks;
        const char* p = par.c_str();
        while (*p) {
            while (*p && std::isspace(static_cast<unsigned char>(*p))) ++p;
            const char* start = p;
            while (*p && !std::isspace(static_cast<unsigned char>(*p))) ++p;
            if (p != start) toks.push_back(lower(std::string_view(start, static_cast<size_t>(p - start))));
        }
        size_t i = 0;
        if (i < toks.size() && toks[i] == "defer") ++i;
        if (i < toks.size()) { align = toks[i]; ++i; }
        if (i < toks.size() && toks[i] == "slice") slice = true;
    }

    float sx = vpW / vb[2], sy = vpH / vb[3];
    float ax = 0.5f, ay = 0.5f;
    if (align != "none") {
        float s = slice ? std::max(sx, sy) : std::min(sx, sy);
        sx = sy = s;
        if (align.size() >= 8) {
            if (align.compare(0, 4, "xmin") == 0) ax = 0.0f;
            else if (align.compare(0, 4, "xmax") == 0) ax = 1.0f;
            if (align.compare(4, 4, "ymin") == 0) ay = 0.0f;
            else if (align.compare(4, 4, "ymax") == 0) ay = 1.0f;
        }
    }
    float tx = (vpW - vb[2] * sx) * (align == "none" ? 0.0f : ax) - vb[0] * sx;
    float ty = (vpH - vb[3] * sy) * (align == "none" ? 0.0f : ay) - vb[1] * sy;
    return gfx::Matrix{sx, 0, 0, sy, tx, ty};
}

namespace {
thread_local bool readOutside = false;

const dom::Element* findWithin(const dom::Element* root, const std::string& id) {
    if (attrOf(root, "id") == id) return root;
    for (const dom::Element* c : root->children())
        if (const dom::Element* hit = findWithin(c, id)) return hit;
    return nullptr;
}
}  // namespace

const dom::Element* findById(const dom::Element* root, const std::string& id) {
    if (const dom::Element* hit = findWithin(root, id)) return hit;
    readOutside = true;
    dom::Document* doc = root->document();
    return doc ? doc->getElementById(id) : nullptr;
}

bool takeReadOutside() { return std::exchange(readOutside, false); }
void noteReadOutside() { readOutside = true; }

namespace {
// SVG images are read off the main thread too.
std::mutex languagesMutex;
std::string languages = "en-us,en";

std::string userLanguages() {
    std::lock_guard<std::mutex> lock(languagesMutex);
    return languages;
}
}  // namespace

void setUserLanguages(const std::string& commaSeparated) {
    std::string next = lower(commaSeparated);
    std::lock_guard<std::mutex> lock(languagesMutex);
    languages = std::move(next);
}

bool conditionsHold(const dom::Element* el) {
    // (an empty list names an extension that is not known)
    if (el->hasAttribute("requiredExtensions") || el->hasAttribute("requiredextensions")) return false;
    if (!el->hasAttribute("systemLanguage") && !el->hasAttribute("systemlanguage")) return true;
    auto words = [](const std::string& s) {
        std::vector<std::string> out;
        for (size_t i = 0; i <= s.size();) {
            size_t b = s.find(',', i);
            if (b == std::string::npos) b = s.size();
            const size_t a = s.find_first_not_of(" \t\r\n", i);
            if (a < b) out.push_back(lower(std::string_view(s).substr(a, s.find_last_not_of(" \t\r\n", b - 1) + 1 - a)));
            i = b + 1;
        }
        return out;
    };
    const std::vector<std::string> mine = words(userLanguages());
    for (const std::string& w : words(attrOf(el, "systemLanguage")))
        for (const std::string& u : mine)
            if (u == w || (u.size() > w.size() && u.compare(0, w.size(), w) == 0 && u[w.size()] == '-')) return true;
    return false;
}

std::string shapeToPathData(const dom::Element* el, float vpW, float vpH) {
    std::string tag = lower(el->tagName());
    char buf[512];

    if (tag == "path") {
        // The `d` property: path("...").
        if (const std::string* styled = rawStyle(el, "d"); styled && styled->compare(0, 5, "path(") == 0) {
            const size_t open = styled->find_first_of("\"'");
            const size_t close = styled->find_last_of("\"'");
            if (open != std::string::npos && close > open) return styled->substr(open + 1, close - open - 1);
        }
        return attrOf(el, "d");
    }
    if (tag == "rect") {
        float w = attrLength(el, "width", vpW, -1.0f), h = attrLength(el, "height", vpH, -1.0f);
        if (w <= 0 || h <= 0) return "";
        float x = attrLength(el, "x", vpW), y = attrLength(el, "y", vpH);
        float rx = attrLength(el, "rx", vpW, -1.0f), ry = attrLength(el, "ry", vpH, -1.0f);
        if (rx < 0 && ry < 0) { rx = ry = 0; }
        else if (rx < 0) rx = ry;
        else if (ry < 0) ry = rx;
        rx = std::min(rx, w / 2.0f);
        ry = std::min(ry, h / 2.0f);
        if (rx <= 0 || ry <= 0) {
            std::snprintf(buf, sizeof(buf), "M%.9g %.9gh%.9gv%.9gh%.9gZ", x, y, w, h, -w);
            return buf;
        }
        std::snprintf(buf, sizeof(buf),
            "M%.9g %.9gh%.9ga%.9g %.9g 0 0 1 %.9g %.9gv%.9ga%.9g %.9g 0 0 1 %.9g %.9g"
            "h%.9ga%.9g %.9g 0 0 1 %.9g %.9gv%.9ga%.9g %.9g 0 0 1 %.9g %.9gZ",
            x + rx, y, w - 2 * rx,           // top edge
            rx, ry, rx, ry,                  // top-right arc
            h - 2 * ry,                      // right edge
            rx, ry, -rx, ry,                 // bottom-right arc
            -(w - 2 * rx),                   // bottom edge
            rx, ry, -rx, -ry,                // bottom-left arc
            -(h - 2 * ry),                   // left edge
            rx, ry, rx, -ry);                // top-left arc
        return buf;
    }
    if (tag == "circle") {
        float vpDiag = (vpW > 0.0f && vpH > 0.0f) ? (std::hypot(vpW, vpH) * 0.70710678f) : 0.0f;
        float r = attrLength(el, "r", vpDiag, -1.0f);
        if (r <= 0) return "";
        float cx = attrLength(el, "cx", vpW), cy = attrLength(el, "cy", vpH);
        // SVG-2 canonical circle path: start at (cx+r, cy) and sweep clockwise
        // through four quarter arcs, matching Blink so that
        // stroke-dasharray phases align with Chromium.
        std::snprintf(buf, sizeof(buf),
            "M%.9g %.9gA%.9g %.9g 0 0 1 %.9g %.9gA%.9g %.9g 0 0 1 %.9g %.9gA%.9g %.9g 0 0 1 %.9g %.9gA%.9g %.9g 0 0 1 %.9g %.9gZ",
            cx + r, cy,
            r, r, cx, cy + r,
            r, r, cx - r, cy,
            r, r, cx, cy - r,
            r, r, cx + r, cy);
        return buf;
    }
    if (tag == "ellipse") {
        float rx = attrLength(el, "rx", vpW, -1.0f), ry = attrLength(el, "ry", vpH, -1.0f);
        if (rx < 0) rx = ry;
        if (ry < 0) ry = rx;
        if (rx <= 0 || ry <= 0) return "";
        float cx = attrLength(el, "cx", vpW), cy = attrLength(el, "cy", vpH);
        std::snprintf(buf, sizeof(buf),
            "M%.9g %.9gA%.9g %.9g 0 0 1 %.9g %.9gA%.9g %.9g 0 0 1 %.9g %.9gA%.9g %.9g 0 0 1 %.9g %.9gA%.9g %.9g 0 0 1 %.9g %.9gZ",
            cx + rx, cy,
            rx, ry, cx, cy + ry,
            rx, ry, cx - rx, cy,
            rx, ry, cx, cy - ry,
            rx, ry, cx + rx, cy);
        return buf;
    }
    if (tag == "line") {
        float x1 = attrLength(el, "x1", vpW), y1 = attrLength(el, "y1", vpH);
        float x2 = attrLength(el, "x2", vpW), y2 = attrLength(el, "y2", vpH);
        std::snprintf(buf, sizeof(buf), "M%.9g %.9gL%.9g %.9g", x1, y1, x2, y2);
        return buf;
    }
    if (tag == "polygon" || tag == "polyline") {
        std::vector<float> pts = parseNumberList(attrOf(el, "points"));
        if (pts.size() < 4) return "";
        std::string d;
        char pb[64];
        for (size_t i = 0; i + 1 < pts.size(); i += 2) {
            std::snprintf(pb, sizeof(pb), "%c%.9g %.9g", i == 0 ? 'M' : 'L', pts[i], pts[i + 1]);
            d += pb;
        }
        if (tag == "polygon") d += 'Z';
        return d;
    }
    return "";
}

bool pathBounds(const std::string& d, gfx::Rect& out) {
    if (d.empty()) return false;
    const std::optional<gfx::Path> p = gfx::parseSvgPath(d);
    if (!p || p->empty()) return false;
    out = p->bounds();
    return true;
}

namespace {

struct UseInstance {
    const dom::Element* target;
    const dom::Element* use;
};
thread_local std::vector<UseInstance> tUseInstances;

bool sameValue(const std::string* a, const std::string* b) {
    return a == b || (a && b && *a == *b);
}

bool isInheritedSvgProperty(std::string_view p) {
    static constexpr std::string_view kInherited[] = {
        "fill", "fill-opacity", "fill-rule", "stroke", "stroke-opacity", "stroke-width",
        "stroke-linecap", "stroke-linejoin", "stroke-miterlimit", "stroke-dasharray",
        "stroke-dashoffset", "clip-rule", "color", "visibility", "font-family", "font-size",
        "font-weight", "font-style", "text-anchor", "dominant-baseline", "direction",
        "letter-spacing", "word-spacing", "marker-start", "marker-mid", "marker-end",
        "paint-order", "color-interpolation-filters", "pointer-events",
    };
    for (std::string_view k : kInherited)
        if (k == p) return true;
    return false;
}

// Whether `el` itself gives `prop` a value, by attribute or in its style.
bool declares(const dom::Element* el, const std::string& prop) {
    const std::string& given = el->getAttribute(prop);
    if (!given.empty()) return given != "inherit";
    const auto& own = el->style().properties();
    const auto it = own.find(prop);
    return it != own.end() && it->second != "inherit";
}

// `el`'s value of `prop` with the innermost `level` use instances applied.
const std::string* instanceStyle(const dom::Element* el, const char* prop, size_t level) {
    if (level == 0 || !isInheritedSvgProperty(prop)) return rawStyle(el, prop);
    const UseInstance& inst = tUseInstances[level - 1];
    const std::string* v = rawStyle(el, prop);
    for (const dom::Element* cur = el; cur;) {
        const dom::Element* p = cur->parentElement();
        const bool differs = !p || !sameValue(rawStyle(cur, prop), rawStyle(p, prop)) || declares(cur, prop);
        if (cur == inst.target)
            return differs ? v : instanceStyle(inst.use, prop, level - 1);
        if (differs) return v;   // set on the way up: the element's own value
        cur = p;
    }
    return instanceStyle(el, prop, level - 1);   // not inside this instance
}

const std::string* lookupStyle(const dom::Element* el, const char* prop) {
    return tUseInstances.empty() ? rawStyle(el, prop) : instanceStyle(el, prop, tUseInstances.size());
}

} // namespace

UseInstanceScope::UseInstanceScope(const dom::Element* target, const dom::Element* use) {
    tUseInstances.push_back({target, use});
}

UseInstanceScope::~UseInstanceScope() { tUseInstances.pop_back(); }

const dom::Element* instancedBy(const dom::Element* target) {
    for (auto it = tUseInstances.rbegin(); it != tUseInstances.rend(); ++it)
        if (it->target == target) return it->use;
    return nullptr;
}

std::string styleOr(const dom::Element* el, const char* prop, const char* fallback) {
    const std::string* v = lookupStyle(el, prop);
    return v ? *v : std::string(fallback);
}

float styleFloat(const dom::Element* el, const char* prop, float fallback) {
    const std::string* v = lookupStyle(el, prop);
    if (!v) return fallback;
    char* end = nullptr;
    float f = std::strtof(v->c_str(), &end);
    if (end == v->c_str() || !std::isfinite(f)) return lengthOf(*v, el, 0.0f, fallback);
    if (*end == '%') return f / 100.0f;   // opacity-like properties: 50% == 0.5
    return *end ? lengthOf(*v, el, 0.0f, fallback) : f;
}

float styleLength(const dom::Element* el, const char* prop, float refSize, float fallback) {
    const std::string* v = lookupStyle(el, prop);
    return v ? lengthOf(*v, el, refSize, fallback) : fallback;
}

gfx::Stroke strokeOf(const dom::Element* el, float diag, const gfx::Path* path) {
    gfx::Stroke s;
    s.width = styleLength(el, "stroke-width", diag, 1.0f);
    const std::string cap = styleOr(el, "stroke-linecap", "butt"), join = styleOr(el, "stroke-linejoin", "miter");
    s.cap = cap == "round" ? gfx::Stroke::Cap::Round : cap == "square" ? gfx::Stroke::Cap::Square : gfx::Stroke::Cap::Butt;
    s.join = join == "round" ? gfx::Stroke::Join::Round : join == "bevel" ? gfx::Stroke::Join::Bevel : gfx::Stroke::Join::Miter;
    s.miterLimit = styleFloat(el, "stroke-miterlimit", 4.0f);
    s.dashOffset = styleLength(el, "stroke-dashoffset", diag, 0.0f);

    const std::string list = styleOr(el, "stroke-dasharray", "none");
    if (list.empty() || list == "none") return s;
    bool any = false;
    std::vector<float> dash;
    for (size_t i = 0; (i = list.find_first_not_of(" \t\r\n,", i)) != std::string::npos;) {
        size_t end = list.find_first_of(" \t\r\n,", i);
        if (end == std::string::npos) end = list.size();
        const float v = lengthOf(list.substr(i, end - i), el, diag, -1.0f);
        if (v < 0) return s;
        any = any || v > 0;
        dash.push_back(v);
        i = end;
    }
    if (!any) return s;
    if (dash.size() % 2 == 1) {   // an odd list goes round twice
        const std::vector<float> once = dash;
        dash.insert(dash.end(), once.begin(), once.end());
    }
    if (const float authored = path ? attrFloat(el, "pathLength", 0.0f) : 0.0f; authored > 0) {
        const float k = gfx::PathMeasure(*path, 0.01f, true).length() / authored;
        for (float& v : dash) v *= k;
        s.dashOffset *= k;
    }
    s.dash = std::move(dash);
    return s;
}

namespace {
bool ieq(const std::string& a, const char* b) {
    size_t n = 0;
    for (; b[n]; ++n) {
        if (n >= a.size()) return false;
        if (std::tolower(static_cast<unsigned char>(a[n])) !=
            std::tolower(static_cast<unsigned char>(b[n]))) return false;
    }
    return n == a.size();
}
} // namespace

bool resolveColor(const std::string& v, const bromath::Color& current, bromath::Color& out) {
    if (v.empty() || ieq(v, "none") || ieq(v, "transparent")) {
        if (ieq(v, "transparent")) { out = bromath::Color{0, 0, 0, 0}; return true; }
        return false;
    }
    if (ieq(v, "currentcolor")) { out = current; return true; }
    return DrawTraversal::tryParseColor(v, out);
}

bromath::Color currentColorOf(const dom::Element* el) {
    bromath::Color c{0, 0, 0, 1};
    resolveColor(styleOr(el, "color", "black"), bromath::Color{0, 0, 0, 1}, c);
    return c;
}

std::string urlRef(const std::string& v, std::string* rest) {
    size_t a = v.find_first_not_of(" \t\n\r");
    if (a == std::string::npos || v.compare(a, 4, "url(") != 0) return {};
    size_t close = v.find(')', a);
    std::string ref = v.substr(a + 4, close == std::string::npos ? std::string::npos : close - a - 4);
    if (rest) *rest = close == std::string::npos ? std::string() : v.substr(close + 1);
    ref.erase(std::remove(ref.begin(), ref.end(), '"'), ref.end());
    ref.erase(std::remove(ref.begin(), ref.end(), '\''), ref.end());
    if (size_t h = ref.find('#'); h != std::string::npos) ref = ref.substr(h + 1);
    size_t s = ref.find_first_not_of(" \t");
    if (s == std::string::npos) return {};
    return ref.substr(s, ref.find_last_not_of(" \t") - s + 1);
}

const std::string& hrefOf(const dom::Element* el) {
    const std::string& h = attrOf(el, "href");
    if (!h.empty()) return h;
    return attrOf(el, "xlink:href");
}

const dom::Element* hrefTarget(const dom::Element* el, const dom::Element* root) {
    const std::string& h = hrefOf(el);
    if (h.size() < 2 || h[0] != '#') return nullptr;
    const dom::Element* t = findById(root, h.substr(1));
    return t == el ? nullptr : t;
}

} // namespace bro::layout::svgcommon
