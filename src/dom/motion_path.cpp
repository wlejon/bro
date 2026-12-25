#include "dom/motion_path.h"

#include "dom/document.h"
#include "dom/element.h"
#include "dom/element_geometry.h"
#include "gfx/path.h"
#include "layout/box.h"
#include "layout/formatting_context.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <optional>
#include <string_view>
#include <unordered_map>

namespace bro::dom {

using htmlayout::css::ComputedStyle;
using htmlayout::layout::LayoutBox;

std::vector<std::string> splitValueWords(std::string_view value) {
    std::vector<std::string> out;
    std::string word;
    int depth = 0;
    char quote = 0;
    for (char c : value) {
        if (quote) {
            if (c == quote) quote = 0;
        } else if (c == '"' || c == '\'') {
            quote = c;
        } else if (c == '(') {
            ++depth;
        } else if (c == ')') {
            --depth;
        } else if (depth == 0 && std::isspace(static_cast<unsigned char>(c))) {
            if (!word.empty()) out.push_back(std::move(word));
            word.clear();
            continue;
        }
        word += c;
    }
    if (!word.empty()) out.push_back(std::move(word));
    return out;
}

namespace {

constexpr float kPi = 3.14159265358979323846f;

const std::string& value(const ComputedStyle& style, const char* prop) {
    static const std::string empty;
    const auto it = style.find(prop);
    return it != style.end() ? it->second : empty;
}

float fontSizeOf(const ComputedStyle& style) {
    const float px = std::strtof(value(style, "font-size").c_str(), nullptr);
    return px > 0 ? px : 16.0f;
}

bool angleDegrees(const std::string& word, float& degrees) {
    char* end = nullptr;
    const float v = std::strtof(word.c_str(), &end);
    if (end == word.c_str()) return false;
    const std::string_view unit(end);
    if (unit == "deg" || (unit.empty() && v == 0)) degrees = v;
    else if (unit == "rad") degrees = v * 180.0f / kPi;
    else if (unit == "turn") degrees = v * 360.0f;
    else if (unit == "grad") degrees = v * 0.9f;
    else return false;
    return true;
}

// "name(inner)" as its two parts.
bool splitFunction(const std::string& word, std::string& name, std::string& inner) {
    const size_t open = word.find('(');
    if (open == std::string::npos || word.back() != ')') return false;
    name = word.substr(0, open);
    for (char& c : name) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    inner = word.substr(open + 1, word.size() - open - 2);
    return true;
}

std::vector<std::string> splitCommas(const std::string& s) {
    std::vector<std::string> out(1);
    int depth = 0;
    char quote = 0;
    for (char c : s) {
        if (quote) {
            if (c == quote) quote = 0;
        } else if (c == '"' || c == '\'') {
            quote = c;
        } else if (c == '(') {
            ++depth;
        } else if (c == ')') {
            --depth;
        } else if (c == ',' && depth == 0) {
            out.emplace_back();
            continue;
        }
        out.back() += c;
    }
    return out;
}

std::string unquoted(std::string s) {
    while (!s.empty() && std::isspace(static_cast<unsigned char>(s.front()))) s.erase(s.begin());
    while (!s.empty() && std::isspace(static_cast<unsigned char>(s.back()))) s.pop_back();
    if (s.size() >= 2 && (s.front() == '"' || s.front() == '\'') && s.back() == s.front()) s = s.substr(1, s.size() - 2);
    return s;
}

float lengthOf(const std::string& word, float basis, float fontSize) {
    return htmlayout::layout::resolveLength(word, basis, fontSize);
}

// A CSS <position> of one to four words in a box of `w` x `h`.
gfx::Point positionIn(const std::vector<std::string>& words, float w, float h, float fontSize) {
    gfx::Point p{w * 0.5f, h * 0.5f};
    if (words.empty()) return p;
    auto vertical = [](const std::string& s) { return s == "top" || s == "bottom"; };
    auto horizontal = [](const std::string& s) { return s == "left" || s == "right"; };
    auto along = [&](const std::string& s, float size) {
        if (s == "left" || s == "top") return 0.0f;
        if (s == "right" || s == "bottom") return size;
        if (s == "center") return size * 0.5f;
        return lengthOf(s, size, fontSize);
    };
    if (words.size() == 1) {
        if (vertical(words[0])) p.y = along(words[0], h);
        else p.x = along(words[0], w);
        return p;
    }
    if (words.size() == 2) {
        const bool swapped = vertical(words[0]) || horizontal(words[1]);
        p.x = along(words[swapped ? 1 : 0], w);
        p.y = along(words[swapped ? 0 : 1], h);
        return p;
    }
    // An edge, and how far in from it.
    for (size_t i = 0; i < words.size(); ++i) {
        const std::string& edge = words[i];
        const bool offset = i + 1 < words.size() && !vertical(words[i + 1]) && !horizontal(words[i + 1]) &&
                            words[i + 1] != "center";
        if (edge != "center") {
            const float size = vertical(edge) ? h : w;
            float at = along(edge, size);
            if (offset) {
                const float in = lengthOf(words[i + 1], size, fontSize);
                at = edge == "right" || edge == "bottom" ? at - in : at + in;
            }
            (vertical(edge) ? p.y : p.x) = at;
        }
        if (offset) ++i;
    }
    return p;
}

// ---------------------------------------------------------------------------
// The box a path is placed in
// ---------------------------------------------------------------------------

struct Ancestor {
    const LayoutBox* box;
    const ComputedStyle* style;
};

bool styleHoldsFixed(const ComputedStyle& s) {
    if (hasAnyTransform(s)) return true;
    for (const char* prop : {"filter", "backdrop-filter", "perspective"}) {
        const std::string& v = value(s, prop);
        if (!v.empty() && v != "none") return true;
    }
    const std::string& contain = value(s, "contain");
    return contain.find("paint") != std::string::npos || contain.find("layout") != std::string::npos ||
           contain.find("strict") != std::string::npos || contain.find("content") != std::string::npos;
}

// The box an offset path is worked out for.
struct Subject {
    const LayoutBox* box = nullptr;
    const ComputedStyle* style = nullptr;
    std::vector<Ancestor> ancestors;  // the parent first
    const Document* doc = nullptr;
    float bw = 0, bh = 0, fontSize = 16;
};

// The containing block's box named by `coordBox`, in the coordinates of the
// subject's own border box; `style` gets that of the box, null for the viewport.
gfx::Rect referenceRect(const Subject& s, const std::string& coordBox, const ComputedStyle*& style) {
    const std::string& position = value(*s.style, "position");
    size_t cb = 0;
    if (position == "absolute" || position == "fixed") {
        for (; cb < s.ancestors.size(); ++cb) {
            const ComputedStyle& a = *s.ancestors[cb].style;
            const std::string& p = value(a, "position");
            if (position == "absolute" && !p.empty() && p != "static") break;
            if (styleHoldsFixed(a)) break;
        }
    } else {
        while (cb + 1 < s.ancestors.size() && value(*s.ancestors[cb].style, "display") == "inline") ++cb;
    }
    float x = s.box->contentRect.x - s.box->padding.left - s.box->border.left;
    float y = s.box->contentRect.y - s.box->padding.top - s.box->border.top;
    for (size_t i = 0; i < cb && i < s.ancestors.size(); ++i) {
        x += s.ancestors[i].box->contentRect.x;
        y += s.ancestors[i].box->contentRect.y;
    }
    if (cb >= s.ancestors.size()) {
        style = nullptr;
        const float w = s.doc ? s.doc->layoutViewportWidth() : 0.0f, h = s.doc ? s.doc->layoutViewportHeight() : 0.0f;
        return gfx::Rect::xywh(-x, -y, w, h);
    }
    const LayoutBox& b = *s.ancestors[cb].box;
    style = s.ancestors[cb].style;
    float l = 0, t = 0, w = b.contentRect.width, h = b.contentRect.height;
    if (coordBox != "content-box" && coordBox != "fill-box") {
        l -= b.padding.left;
        t -= b.padding.top;
        w += b.padding.left + b.padding.right;
        h += b.padding.top + b.padding.bottom;
        if (coordBox != "padding-box") {
            l -= b.border.left;
            t -= b.border.top;
            w += b.border.left + b.border.right;
            h += b.border.top + b.border.bottom;
        }
    }
    return gfx::Rect::xywh(l - x, t - y, w, h);
}

// ---------------------------------------------------------------------------
// Paths
// ---------------------------------------------------------------------------

struct Track {
    std::unique_ptr<gfx::PathMeasure> measure;
    gfx::Point start;
    bool closed = false;
};

Track makeTrack(const gfx::Path& path) {
    Track t;
    t.measure = std::make_unique<gfx::PathMeasure>(path, 0.01f, /*allContours=*/true);
    if (!path.points().empty()) t.start = path.points().front();
    if (!path.verbs().empty()) {
        const std::optional<gfx::Point> last = path.lastPoint();
        t.closed = path.verbs().back() == gfx::Path::Verb::Close || (last && (*last - t.start).length() < 1e-3f);
    }
    return t;
}

// The measured path for `key`, built once: a path is asked for by every paint,
// hit test and geometry read of its box. (Per thread: an SVG image is drawn on
// the one that decodes it.)
template <class Build>
const Track& trackFor(const std::string& key, Build&& build) {
    thread_local std::unordered_map<std::string, Track> cache;
    if (const auto it = cache.find(key); it != cache.end()) return it->second;
    if (cache.size() >= 64) cache.clear();
    return cache.emplace(key, makeTrack(build())).first->second;
}

// SVG's basic shapes, starting where their stroke's dashes do.
gfx::Path svgShape(const Element& el) {
    auto num = [&el](const char* name) { return std::strtof(el.getAttribute(name).c_str(), nullptr); };
    const std::string& tag = el.tagName();
    gfx::Path p;
    if (tag == "path") {
        if (std::optional<gfx::Path> parsed = gfx::parseSvgPath(el.getAttribute("d"))) p = std::move(*parsed);
    } else if (tag == "circle" || tag == "ellipse") {
        const float cx = num("cx"), cy = num("cy");
        const float rx = num(tag == "circle" ? "r" : "rx"), ry = num(tag == "circle" ? "r" : "ry");
        if (rx > 0 && ry > 0) p.addOval(gfx::Rect::xywh(cx - rx, cy - ry, rx * 2, ry * 2));
    } else if (tag == "rect") {
        const gfx::Rect r = gfx::Rect::xywh(num("x"), num("y"), num("width"), num("height"));
        float rx = num("rx"), ry = num("ry");
        if (!el.hasAttribute("rx")) rx = ry;
        if (!el.hasAttribute("ry")) ry = rx;
        if (r.empty()) return p;
        if (rx > 0 && ry > 0) p.addRRect(gfx::RRect::make(r, rx, ry));
        else p.addRect(r);
    } else if (tag == "line") {
        p.moveTo(num("x1"), num("y1")).lineTo(num("x2"), num("y2"));
    } else if (tag == "polyline" || tag == "polygon") {
        std::vector<gfx::Point> pts;
        const std::string& list = el.getAttribute("points");
        const char* s = list.c_str();
        while (*s) {
            float xy[2] = {0, 0};
            int got = 0;
            for (; got < 2; ++got) {
                while (*s && (std::isspace(static_cast<unsigned char>(*s)) || *s == ',')) ++s;
                char* end = nullptr;
                xy[got] = std::strtof(s, &end);
                if (end == s) break;
                s = end;
            }
            if (got < 2) break;
            pts.push_back({xy[0], xy[1]});
        }
        if (pts.size() > 1) p.addPolygon(pts, tag == "polygon");
    }
    return p;
}

// `a [b [c [d]]] [/ e [f [g [h]]]]` as border radii, in a box of `w` x `h`.
std::array<gfx::Point, 4> cornerRadii(const std::vector<std::string>& words, float w, float h, float fontSize) {
    std::vector<std::string> list[2];
    int side = 0;
    for (const std::string& word : words) {
        if (word == "/") side = 1;
        else if (list[side].size() < 4) list[side].push_back(word);
    }
    if (list[1].empty()) list[1] = list[0];
    std::array<gfx::Point, 4> out{};
    auto corner = [](const std::vector<std::string>& l, size_t i) -> const std::string* {
        if (l.empty()) return nullptr;
        if (i < l.size()) return &l[i];
        if (i == 3 && l.size() > 1) return &l[1];
        return &l[0];
    };
    for (size_t i = 0; i < 4; ++i) {
        if (const std::string* r = corner(list[0], i)) out[i].x = std::max(0.0f, lengthOf(*r, w, fontSize));
        if (const std::string* r = corner(list[1], i)) out[i].y = std::max(0.0f, lengthOf(*r, h, fontSize));
    }
    return out;
}

gfx::Path roundedRect(const gfx::Rect& rect, const std::array<gfx::Point, 4>& radii) {
    gfx::Path p;
    const gfx::Point r[4] = {radii[0], radii[1], radii[2], radii[3]};
    const gfx::RRect rr = gfx::RRect::make(rect, r);
    if (rr.isRect()) p.addRect(rect);
    else p.addRRect(rr);
    return p;
}

// Where a ray or a circle without `at` starts, in the coordinates of `ref`.
gfx::Point startPosition(const Subject& s, const gfx::Rect& ref) {
    const std::string& v = value(*s.style, "offset-position");
    if (v.empty() || v == "normal") return {ref.width() * 0.5f, ref.height() * 0.5f};
    if (v == "auto") return {-ref.left, -ref.top};  // where the box itself is
    return positionIn(splitValueWords(v), ref.width(), ref.height(), s.fontSize);
}

// The words before `at`, and the position after it (or the start position).
gfx::Point takePosition(std::vector<std::string>& words, const Subject& s, const gfx::Rect& ref) {
    const auto at = std::find(words.begin(), words.end(), "at");
    if (at == words.end()) return startPosition(s, ref);
    const std::vector<std::string> pos(at + 1, words.end());
    words.erase(at, words.end());
    return positionIn(pos, ref.width(), ref.height(), s.fontSize);
}

// circle()'s and ellipse()'s radius along one axis, `low` and `high` being the
// distances to its two sides.
float sideRadius(const std::string& word, float low, float high, float basis, float fontSize) {
    if (word.empty() || word == "closest-side") return std::min(std::fabs(low), std::fabs(high));
    if (word == "farthest-side") return std::max(std::fabs(low), std::fabs(high));
    return std::max(0.0f, lengthOf(word, basis, fontSize));
}

// A basic shape in the coordinates of a `ref`-sized box at the origin.
gfx::Path basicShape(const std::string& name, const std::string& inner, const Subject& s, const gfx::Rect& ref) {
    const float w = ref.width(), h = ref.height();
    gfx::Path p;
    if (name == "polygon") {
        std::vector<gfx::Point> pts;
        for (const std::string& pair : splitCommas(inner)) {
            const std::vector<std::string> xy = splitValueWords(pair);
            if (xy.size() == 2) pts.push_back({lengthOf(xy[0], w, s.fontSize), lengthOf(xy[1], h, s.fontSize)});
        }
        if (pts.size() > 1) p.addPolygon(pts, true);
        return p;
    }
    std::vector<std::string> words = splitValueWords(inner);
    if (name == "circle" || name == "ellipse") {
        const gfx::Point c = takePosition(words, s, ref);
        float rx, ry;
        if (name == "circle") {
            const std::string size = words.empty() ? std::string("closest-side") : words[0];
            const float dx0 = std::fabs(c.x), dx1 = std::fabs(w - c.x), dy0 = std::fabs(c.y), dy1 = std::fabs(h - c.y);
            if (size == "closest-side") rx = std::min({dx0, dx1, dy0, dy1});
            else if (size == "farthest-side") rx = std::max({dx0, dx1, dy0, dy1});
            else if (size == "closest-corner") rx = std::hypot(std::min(dx0, dx1), std::min(dy0, dy1));
            else if (size == "farthest-corner") rx = std::hypot(std::max(dx0, dx1), std::max(dy0, dy1));
            else rx = std::max(0.0f, lengthOf(size, std::hypot(w, h) / std::sqrt(2.0f), s.fontSize));
            ry = rx;
        } else {
            rx = sideRadius(words.empty() ? std::string() : words[0], c.x, w - c.x, w, s.fontSize);
            ry = sideRadius(words.size() < 2 ? std::string() : words[1], c.y, h - c.y, h, s.fontSize);
        }
        if (rx > 0 && ry > 0) p.addOval(gfx::Rect::xywh(c.x - rx, c.y - ry, rx * 2, ry * 2));
        else p.moveTo(c);
        return p;
    }
    // inset(), rect(), xywh(): up to four lengths, and `round` radii.
    std::vector<std::string> radii;
    if (const auto round = std::find(words.begin(), words.end(), "round"); round != words.end()) {
        radii.assign(round + 1, words.end());
        words.erase(round, words.end());
    }
    if (words.empty()) return p;
    gfx::Rect r;
    if (name == "xywh") {
        if (words.size() < 4) return p;
        r = gfx::Rect::xywh(lengthOf(words[0], w, s.fontSize), lengthOf(words[1], h, s.fontSize),
                            lengthOf(words[2], w, s.fontSize), lengthOf(words[3], h, s.fontSize));
    } else {
        const std::string& top = words[0];
        const std::string& right = words.size() > 1 ? words[1] : top;
        const std::string& bottom = words.size() > 2 ? words[2] : top;
        const std::string& left = words.size() > 3 ? words[3] : right;
        auto edge = [&](const std::string& v, float size, float ifAuto) {
            return v == "auto" ? ifAuto : lengthOf(v, size, s.fontSize);
        };
        if (name == "rect") r = {edge(left, w, 0), edge(top, h, 0), edge(right, w, w), edge(bottom, h, h)};
        else r = {edge(left, w, 0), edge(top, h, 0), w - edge(right, w, 0), h - edge(bottom, h, 0)};
    }
    // Insets that meet leave their middle.
    if (r.right < r.left) r.left = r.right = (r.left + r.right) * 0.5f;
    if (r.bottom < r.top) r.top = r.bottom = (r.top + r.bottom) * 0.5f;
    return roundedRect(r, cornerRadii(radii, r.width(), r.height(), s.fontSize));
}

struct Placement {
    gfx::Point pos;
    float angle = 0;  // of the path's direction, degrees
};

bool placeOnTrack(const Track& track, const std::string& distance, float fontSize, Placement& out) {
    const float len = track.measure->length();
    float d = distance.empty() ? 0.0f : lengthOf(distance, len, fontSize);
    if (track.closed && len > 0 && (d < 0 || d > len)) {
        d = std::fmod(d, len);
        if (d < 0) d += len;
    }
    gfx::Point tangent;
    if (track.measure->at(d, out.pos, tangent)) out.angle = std::atan2(tangent.y, tangent.x) * 180.0f / kPi;
    else out.pos = track.start;
    return true;
}

// ray(<angle> && <size>? && contain? && [at <position>]?)
bool placeOnRay(const std::string& inner, const Subject& s, const gfx::Rect& ref, const std::string& distance,
                Placement& out) {
    std::vector<std::string> words = splitValueWords(inner);
    const gfx::Point from = takePosition(words, s, ref);
    float degrees = 0;
    bool haveAngle = false, contain = false;
    std::string size = "closest-side";
    for (const std::string& word : words) {
        if (word == "contain") contain = true;
        else if (!haveAngle && angleDegrees(word, degrees)) haveAngle = true;
        else size = word;
    }
    if (!haveAngle) return false;
    const float rad = degrees * kPi / 180.0f;
    const gfx::Point dir{std::sin(rad), -std::cos(rad)};
    const float w = ref.width(), h = ref.height();
    const float dx0 = std::fabs(from.x), dx1 = std::fabs(w - from.x), dy0 = std::fabs(from.y), dy1 = std::fabs(h - from.y);
    float len = 0;
    if (size == "closest-side") {
        len = std::min({dx0, dx1, dy0, dy1});
    } else if (size == "farthest-side") {
        len = std::max({dx0, dx1, dy0, dy1});
    } else if (size == "closest-corner") {
        len = std::hypot(std::min(dx0, dx1), std::min(dy0, dy1));
    } else if (size == "farthest-corner") {
        len = std::hypot(std::max(dx0, dx1), std::max(dy0, dy1));
    } else if (size == "sides") {
        if (from.x >= 0 && from.x <= w && from.y >= 0 && from.y <= h) {
            len = 1e30f;
            if (dir.x > 1e-6f) len = std::min(len, (w - from.x) / dir.x);
            if (dir.x < -1e-6f) len = std::min(len, from.x / -dir.x);
            if (dir.y > 1e-6f) len = std::min(len, (h - from.y) / dir.y);
            if (dir.y < -1e-6f) len = std::min(len, from.y / -dir.y);
        }
    } else {
        return false;
    }
    if (contain) len = std::max(0.0f, len - std::max(s.bw, s.bh) * 0.5f);
    const float d = distance.empty() ? 0.0f : lengthOf(distance, len, s.fontSize);
    out.pos = from + dir * d + gfx::Point{ref.left, ref.top};
    out.angle = degrees - 90.0f;
    return true;
}

bool isCoordBox(const std::string& w) {
    return w == "border-box" || w == "padding-box" || w == "content-box" || w == "margin-box" || w == "fill-box" ||
           w == "stroke-box" || w == "view-box";
}

// The offset-path's function, and its coord-box; both may be left out.
void pathParts(const ComputedStyle& style, std::string& function, std::string& coordBox) {
    for (std::string& word : splitValueWords(value(style, "offset-path"))) {
        if (isCoordBox(word)) coordBox = std::move(word);
        else if (word != "none") function = std::move(word);
    }
}

bool placeBox(const Subject& s, Placement& out) {
    std::string function, coordBox, name, inner;
    pathParts(*s.style, function, coordBox);
    const std::string& distance = value(*s.style, "offset-distance");
    if (!function.empty() && !splitFunction(function, name, inner)) return false;

    // path() and url() lie from the box's own top left corner.
    if (name == "path") {
        const Track& track = trackFor(function, [&] {
            const std::vector<std::string> args = splitCommas(inner);
            // (a leading fill rule says nothing about the outline)
            const std::string first = unquoted(args[0]);
            const size_t skip = first == "nonzero" || first == "evenodd" ? inner.find(',') + 1 : 0;
            return gfx::wholeSvgPath(unquoted(inner.substr(skip))).value_or(gfx::Path{});
        });
        if (track.measure->length() <= 0 && track.start == gfx::Point{} && !track.closed) return false;
        return placeOnTrack(track, distance, s.fontSize, out);
    }
    if (name == "url") {
        const std::string ref = unquoted(inner);
        if (ref.size() < 2 || ref[0] != '#' || !s.doc) return false;
        const Element* shape = const_cast<Document*>(s.doc)->getElementById(ref.substr(1));
        if (!shape) return false;
        std::string key = "url " + shape->tagName();
        for (const char* attr : {"d", "points", "cx", "cy", "r", "rx", "ry", "x", "y", "width", "height", "x1", "y1", "x2", "y2"})
            key += '|' + shape->getAttribute(attr);
        const Track& track = trackFor(key, [&] { return svgShape(*shape); });
        if (track.measure->length() <= 0) return false;
        return placeOnTrack(track, distance, s.fontSize, out);
    }

    const ComputedStyle* holder = nullptr;
    const gfx::Rect ref = referenceRect(s, coordBox, holder);
    if (name == "ray") return placeOnRay(inner, s, ref, distance, out);

    // Shapes are measured from the reference box's corner, and moved after.
    const gfx::Point from = startPosition(s, ref);
    char size[160];
    std::snprintf(size, sizeof size, " %g %g %g %g %g ", ref.width(), ref.height(), from.x, from.y, s.fontSize);
    if (name.empty()) {
        if (coordBox.empty()) return false;
        // The box's own outline, corners as border-radius has them.
        std::array<gfx::Point, 4> radii{};
        std::string key = coordBox + size;
        if (holder) {
            size_t i = 0;
            for (const char* corner : {"border-top-left-radius", "border-top-right-radius", "border-bottom-right-radius",
                                       "border-bottom-left-radius"}) {
                const std::vector<std::string> r = splitValueWords(value(*holder, corner));
                if (!r.empty()) {
                    const float fs = fontSizeOf(*holder);
                    radii[i] = {lengthOf(r[0], ref.width(), fs), lengthOf(r.back(), ref.height(), fs)};
                }
                char c[48];
                std::snprintf(c, sizeof c, "%g %g,", radii[i].x, radii[i].y);
                key += c;
                ++i;
            }
        }
        const Track& track =
            trackFor(key, [&] { return roundedRect(gfx::Rect::xywh(0, 0, ref.width(), ref.height()), radii); });
        placeOnTrack(track, distance, s.fontSize, out);
    } else {
        for (const char* known : {"circle", "ellipse", "inset", "polygon", "rect", "xywh"}) {
            if (name != known) continue;
            const Track& track = trackFor(function + size, [&] { return basicShape(name, inner, s, ref); });
            placeOnTrack(track, distance, s.fontSize, out);
            out.pos = out.pos + gfx::Point{ref.left, ref.top};
            return true;
        }
        return false;
    }
    out.pos = out.pos + gfx::Point{ref.left, ref.top};
    return true;
}

std::string transformOf(const Subject& s) {
    Placement at;
    if (!placeBox(s, at)) return {};
    float turn = 0;
    bool along = false;
    const std::vector<std::string> rotate = splitValueWords(value(*s.style, "offset-rotate"));
    for (const std::string& word : rotate) {
        float degrees = 0;
        if (word == "auto") along = true;
        else if (word == "reverse") { along = true; turn += 180.0f; }
        else if (angleDegrees(word, degrees)) turn += degrees;
    }
    if (rotate.empty()) along = true;
    if (along) turn += at.angle;

    float ox = 0, oy = 0;
    htmlayout::css::parseTransformOrigin(value(*s.style, "transform-origin"), s.bw, s.bh, ox, oy);
    gfx::Point anchor{ox, oy};
    if (const std::string& v = value(*s.style, "offset-anchor"); !v.empty() && v != "auto")
        anchor = positionIn(splitValueWords(v), s.bw, s.bh, s.fontSize);

    char buf[200];
    std::snprintf(buf, sizeof buf, "translate(%.4fpx,%.4fpx) rotate(%.5fdeg) translate(%.4fpx,%.4fpx)", at.pos.x - ox,
                  at.pos.y - oy, turn, ox - anchor.x, oy - anchor.y);
    return buf;
}

}  // namespace

bool hasOffsetPath(const ComputedStyle& style) {
    const std::string& v = value(style, "offset-path");
    return !v.empty() && v != "none";
}

bool offsetPathNeedsContainingBlock(const ComputedStyle& style) {
    if (!hasOffsetPath(style)) return false;
    std::string function, coordBox;
    pathParts(style, function, coordBox);
    return function.rfind("path(", 0) != 0 && function.rfind("url(", 0) != 0;
}

std::string offsetPathTransform(const Element* el, const ComputedStyle& style, float bw, float bh, PseudoId pseudo) {
    if (!el || !hasOffsetPath(style)) return {};
    Subject s;
    s.style = &style;
    s.doc = el->document();
    s.bw = bw;
    s.bh = bh;
    s.fontSize = fontSizeOf(style);
    const Element* parent = el->layoutParent();
    if (pseudo == PseudoId::None) {
        s.box = &el->layoutBox();
    } else {
        s.box = &el->pseudoBox(pseudo == PseudoId::After ? "after" : "before");
        parent = el;
    }
    for (const Element* p = parent; p; p = p->layoutParent()) s.ancestors.push_back({&p->layoutBox(), &p->computedStyle()});
    return transformOf(s);
}

std::string offsetPathTransform(const htmlayout::layout::LayoutNode& node, const Document* doc, float bw, float bh) {
    const ComputedStyle& style = node.computedStyle();
    if (!hasOffsetPath(style)) return {};
    Subject s;
    s.style = &style;
    s.doc = doc;
    s.bw = bw;
    s.bh = bh;
    s.fontSize = fontSizeOf(style);
    s.box = &node.box;
    for (const htmlayout::layout::LayoutNode* p = node.parent(); p; p = p->parent())
        s.ancestors.push_back({&p->box, &p->computedStyle()});
    return transformOf(s);
}

std::string elementTransformString(const Element* el, const ComputedStyle& style, float bw, float bh, PseudoId pseudo) {
    if (!hasOffsetPath(style)) return combinedTransformString(style);
    std::string out = htmlayout::css::combineTransform(value(style, "translate"), value(style, "rotate"),
                                                       value(style, "scale"), {});
    for (const std::string& part : {offsetPathTransform(el, style, bw, bh, pseudo), value(style, "transform")}) {
        if (part.empty() || part == "none") continue;
        if (!out.empty()) out += ' ';
        out += part;
    }
    return out;
}

} // namespace bro::dom
