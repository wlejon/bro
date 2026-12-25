#include "layout/css_shape.h"
#include "layout/css_gradient.h"
#include "layout/formatting_context.h"

#include <css/value_functions.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <limits>
#include <string_view>
#include <utility>
#include <vector>

namespace bro::layout {

namespace {

using Words = std::vector<std::string>;

Words wordsOf(std::string_view s) {
    Words out;
    for (const std::string_view w : htmlayout::css::topLevelParts(s, ' '))
        if (!w.empty()) out.emplace_back(w);
    return out;
}

class PathText {
public:
    PathText& cmd(char c) { d_ += c; return *this; }
    PathText& at(float x, float y) { return num(x).num(y); }
    PathText& num(float v) {
        char buf[32];
        std::snprintf(buf, sizeof buf, "%.3f ", std::isfinite(v) ? v : 0.0f);
        d_ += buf;
        return *this;
    }
    // An arc's flags are one character each: "1.000" would be read as a flag and a number.
    PathText& flag(bool v) { d_ += v ? "1 " : "0 "; return *this; }
    std::string take() { return std::move(d_); }

private:
    std::string d_;
};

struct Box { float w, h, fontSize; };

float lengthOf(const std::string& w, float basis, const Box& box) {
    return htmlayout::layout::resolveLength(w, basis, box.fontSize);
}

// The parts of a one-to-four-value list, in its order: the second stands for
// the fourth, the first for the rest.
template <class T>
std::array<T, 4> fourOf(const std::vector<T>& v) {
    const T& a = v[0];
    const T& b = v.size() > 1 ? v[1] : a;
    return {a, b, v.size() > 2 ? v[2] : a, v.size() > 3 ? v[3] : b};
}

void ellipse(PathText& d, float cx, float cy, float rx, float ry) {
    d.cmd('M').at(cx - rx, cy).cmd('A').at(rx, ry).num(0).flag(true).flag(false).at(cx + rx, cy);
    d.cmd('A').at(rx, ry).num(0).flag(true).flag(false).at(cx - rx, cy).cmd('Z');
}

// A rectangle with the radii after `round`, if any.
void roundedRect(PathText& d, float l, float t, float r, float b, const Words& round, const Box& box) {
    std::array<float, 4> rx{}, ry{};
    if (!round.empty()) {
        const auto slash = std::find(round.begin(), round.end(), "/");
        const Words across(round.begin(), slash), down(slash == round.end() ? round.begin() : slash + 1, slash == round.end() ? slash : round.end());
        if (!across.empty() && !down.empty()) {
            const auto h = fourOf(across), v = fourOf(down);
            for (size_t i = 0; i < 4; ++i) {
                rx[i] = std::max(0.0f, lengthOf(h[i], box.w, box));
                ry[i] = std::max(0.0f, lengthOf(v[i], box.h, box));
            }
        }
    }
    const float w = r - l, h = b - t;
    float k = 1;
    const auto fit = [&](float sum, float side) { if (sum > side && sum > 0) k = std::min(k, side / sum); };
    fit(rx[0] + rx[1], w); fit(rx[3] + rx[2], w); fit(ry[0] + ry[3], h); fit(ry[1] + ry[2], h);
    for (size_t i = 0; i < 4; ++i) { rx[i] *= k; ry[i] *= k; }
    const auto corner = [&](size_t i, float x, float y) {
        if (rx[i] > 0 && ry[i] > 0) d.cmd('A').at(rx[i], ry[i]).num(0).flag(false).flag(true).at(x, y);
        else d.cmd('L').at(x, y);
    };
    d.cmd('M').at(l + rx[0], t).cmd('L').at(r - rx[1], t);
    corner(1, r, t + ry[1]);
    d.cmd('L').at(r, b - ry[2]);
    corner(2, r - rx[2], b);
    d.cmd('L').at(l + rx[3], b);
    corner(3, l, b - ry[3]);
    d.cmd('L').at(l, t + ry[0]);
    corner(0, l + rx[0], t);
    d.cmd('Z');
}

bool circular(bool circle, Words words, const Box& box, PathText& d) {
    render::PointF c{box.w / 2, box.h / 2};
    if (const auto at = std::find(words.begin(), words.end(), "at"); at != words.end()) {
        c = cssPosition(Words(at + 1, words.end()), box.w, box.h);
        words.erase(at, words.end());
    }
    const float l = std::abs(c.x), r = std::abs(box.w - c.x), t = std::abs(c.y), b = std::abs(box.h - c.y);
    const auto along = [&](const std::string& w, float low, float high, float basis) {
        if (w == "closest-side") return std::min(low, high);
        if (w == "farthest-side") return std::max(low, high);
        if (w == "closest-corner") return std::hypot(std::min(l, r), std::min(t, b));
        if (w == "farthest-corner") return std::hypot(std::max(l, r), std::max(t, b));
        return lengthOf(w, basis, box);
    };
    float rx = 0, ry = 0;
    if (circle) {
        if (words.size() > 1) return false;
        const std::string w = words.empty() ? "closest-side" : words[0];
        const float diagonal = std::hypot(box.w, box.h) / std::sqrt(2.0f);
        rx = ry = along(w, std::min(l, t), std::min(r, b), diagonal);
        if (w == "farthest-side") rx = ry = std::max({l, r, t, b});
    } else {
        if (words.size() > 2) return false;
        rx = along(words.empty() ? "closest-side" : words[0], l, r, box.w);
        ry = along(words.size() < 2 ? "closest-side" : words[1], t, b, box.h);
    }
    if (rx > 0 && ry > 0) ellipse(d, c.x, c.y, rx, ry);
    else d.cmd('M').at(0, 0).cmd('Z');  // nothing of the box is left
    return true;
}

bool rectangular(const std::string& name, Words words, const Box& box, PathText& d) {
    Words round;
    if (const auto at = std::find(words.begin(), words.end(), "round"); at != words.end()) {
        round.assign(at + 1, words.end());
        words.erase(at, words.end());
    }
    if (words.empty() || words.size() > 4 || (name != "inset" && words.size() != 4)) return false;
    float l = 0, t = 0, r = 0, b = 0;
    if (name == "xywh") {
        l = lengthOf(words[0], box.w, box);
        t = lengthOf(words[1], box.h, box);
        r = l + std::max(0.0f, lengthOf(words[2], box.w, box));
        b = t + std::max(0.0f, lengthOf(words[3], box.h, box));
    } else {
        const auto v = fourOf(words);
        const bool inset = name == "inset";
        t = v[0] == "auto" ? 0 : lengthOf(v[0], box.h, box);
        r = v[1] == "auto" ? box.w : lengthOf(v[1], box.w, box);
        b = v[2] == "auto" ? box.h : lengthOf(v[2], box.h, box);
        l = v[3] == "auto" ? 0 : lengthOf(v[3], box.w, box);
        if (inset) { r = box.w - r; b = box.h - b; }
        // Insets that meet leave a line where they do, in proportion.
        if (inset && r < l) { const float right = box.w - r; l = r = l + right > 0 ? box.w * l / (l + right) : l; }
        if (inset && b < t) { const float below = box.h - b; t = b = t + below > 0 ? box.h * t / (t + below) : t; }
        r = std::max(r, l);
        b = std::max(b, t);
    }
    roundedRect(d, l, t, r, b, round, box);
    return true;
}

// shape( <fill-rule>? from <position> , <command># )
class ShapeCommands {
public:
    ShapeCommands(const Box& box, PathText& d) : box_(box), d_(d) {}

    bool run(const std::vector<std::string_view>& parts) {
        Words first = wordsOf(parts[0]);
        if (!first.empty() && (first[0] == "nonzero" || first[0] == "evenodd")) first.erase(first.begin());
        if (first.size() < 2 || first[0] != "from") return false;
        now_ = start_ = cssPosition(Words(first.begin() + 1, first.end()), box_.w, box_.h);
        d_.cmd('M').at(now_.x, now_.y);
        for (size_t i = 1; i < parts.size(); ++i)
            if (!command(wordsOf(parts[i]))) return false;
        return true;
    }

private:
    const Box& box_;
    PathText& d_;
    render::PointF now_, start_;

    // The point at `i`, after `to` a position and after `by` a distance.
    bool point(const Words& w, size_t& i, bool by, render::PointF& out) const {
        size_t end = i;
        const auto stops = [](const std::string& s) {
            return s == "with" || s == "of" || s == "/" || s == "from" || s == "cw" || s == "ccw" || s == "large" || s == "small" || s == "rotate";
        };
        while (end < w.size() && !stops(w[end])) ++end;
        if (end - i < 1) return false;
        if (by) {
            if (end - i != 2) return false;
            out = {now_.x + lengthOf(w[i], box_.w, box_), now_.y + lengthOf(w[i + 1], box_.h, box_)};
        } else {
            out = cssPosition(Words(w.begin() + static_cast<long>(i), w.begin() + static_cast<long>(end)), box_.w, box_.h);
        }
        i = end;
        return true;
    }

    // A control point: two lengths from the start, or from what `from` names.
    bool control(const Words& w, size_t& i, bool by, const render::PointF& to, render::PointF& out) const {
        if (!point(w, i, by, out)) return false;
        if (i + 1 >= w.size() || w[i] != "from") return true;
        const std::string& from = w[i + 1];
        const render::PointF base = from == "start" ? now_ : from == "end" ? to : render::PointF{};
        const render::PointF off = by ? render::PointF{out.x - now_.x, out.y - now_.y} : out;
        out = {base.x + off.x, base.y + off.y};
        i += 2;
        return true;
    }

    bool command(const Words& w) {
        if (w.empty()) return false;
        if (w[0] == "close") {
            d_.cmd('Z');
            now_ = start_;
            return w.size() == 1;
        }
        if (w.size() < 3 || (w[1] != "to" && w[1] != "by")) return false;
        const bool by = w[1] == "by";
        size_t i = 2;
        if (w[0] == "hline" || w[0] == "vline") {
            const bool across = w[0] == "hline";
            const float basis = across ? box_.w : box_.h;
            float& c = across ? now_.x : now_.y;
            if (by) c += lengthOf(w[2], basis, box_);
            else if (w[2] == "center") c = basis / 2;
            else if (w[2] == "left" || w[2] == "top") c = 0;
            else c = w[2] == "right" || w[2] == "bottom" ? basis : lengthOf(w[2], basis, box_);
            d_.cmd('L').at(now_.x, now_.y);
            return w.size() == 3;
        }
        render::PointF to;
        if (!point(w, i, by, to)) return false;
        if (w[0] == "move" || w[0] == "line") {
            d_.cmd(w[0] == "move" ? 'M' : 'L').at(to.x, to.y);
            if (w[0] == "move") start_ = to;
        } else if (w[0] == "curve" || w[0] == "smooth") {
            render::PointF a, b;
            const bool with = i < w.size() && w[i] == "with";
            if (!with && w[0] == "curve") return false;
            if (with && !control(w, ++i, by, to, a)) return false;
            const bool two = i < w.size() && w[i] == "/";
            if (two && (w[0] == "smooth" || !control(w, ++i, by, to, b))) return false;
            if (w[0] == "curve") {
                d_.cmd(two ? 'C' : 'Q').at(a.x, a.y);
                if (two) d_.at(b.x, b.y);
            } else {
                d_.cmd(with ? 'S' : 'T');
                if (with) d_.at(a.x, a.y);
            }
            d_.at(to.x, to.y);
        } else if (w[0] == "arc") {
            if (i + 1 >= w.size() || w[i] != "of") return false;
            const float diagonal = std::hypot(box_.w, box_.h) / std::sqrt(2.0f);
            const bool two = i + 2 < w.size() && w[i + 2] != "cw" && w[i + 2] != "ccw" && w[i + 2] != "large" &&
                             w[i + 2] != "small" && w[i + 2] != "rotate";
            const float rx = lengthOf(w[i + 1], two ? box_.w : diagonal, box_);
            const float ry = two ? lengthOf(w[i + 2], box_.h, box_) : rx;
            i += two ? 3 : 2;
            bool large = false, clockwise = false;
            float turn = 0;
            for (; i < w.size(); ++i) {
                if (w[i] == "cw") clockwise = true;
                else if (w[i] == "large") large = true;
                else if (w[i] == "rotate" && i + 1 < w.size() && cssAngle(w[i + 1], turn)) ++i;
                else if (w[i] != "ccw" && w[i] != "small") return false;
            }
            d_.cmd('A').at(rx, ry).num(turn).flag(large).flag(clockwise).at(to.x, to.y);
        } else {
            return false;
        }
        now_ = to;
        return i == w.size();
    }
};

// corner-shape's curvature: superellipse(k) is |x|^(2^k) + |y|^(2^k) = 1.
float curvature(const htmlayout::css::ComputedStyle& style, const char* property) {
    constexpr float inf = std::numeric_limits<float>::infinity();
    const auto it = style.find(property);
    if (it == style.end() || it->second.empty() || it->second == "round") return 1;
    const std::string& v = it->second;
    if (v == "squircle") return 2;
    if (v == "square") return inf;
    if (v == "bevel") return 0;
    if (v == "scoop") return -1;
    if (v == "notch") return -inf;
    if (v.rfind("superellipse(", 0) == 0) {
        const std::string inner = v.substr(13, v.size() - 14);
        if (inner == "infinity") return inf;
        if (inner == "-infinity") return -inf;
        return std::strtof(inner.c_str(), nullptr);
    }
    return 1;
}

constexpr const char* kCornerShapes[4] = {"corner-top-left-shape", "corner-top-right-shape", "corner-bottom-right-shape",
                                          "corner-bottom-left-shape"};

}  // namespace

bool parseCssShape(const std::string& value, float w, float h, float fontSize, CssShape& out) {
    out = {};
    const Box box{w, h, fontSize};
    std::string call;
    bool boxOnly = false;
    for (const std::string& word : wordsOf(value)) {
        if (word.find('(') != std::string::npos) call = word;
        else if (word.ends_with("-box")) boxOnly = true;
        else return false;
    }
    PathText d;
    if (call.empty()) {
        if (!boxOnly) return false;
        roundedRect(d, 0, 0, w, h, {}, box);
        out.path = d.take();
        return true;
    }
    const size_t open = call.find('(');
    if (call.back() != ')') return false;
    const std::string name = call.substr(0, open);
    const std::string inner = call.substr(open + 1, call.size() - open - 2);
    const auto parts = htmlayout::css::topLevelParts(inner, ',');
    const bool evenOdd = parts[0].starts_with("evenodd");
    if (evenOdd) out.rule = render::PathFillRule::EvenOdd;

    if (name == "circle" || name == "ellipse") {
        if (!circular(name == "circle", wordsOf(inner), box, d)) return false;
    } else if (name == "inset" || name == "rect" || name == "xywh") {
        if (!rectangular(name, wordsOf(inner), box, d)) return false;
    } else if (name == "polygon") {
        size_t i = parts[0] == "evenodd" || parts[0] == "nonzero" ? 1 : 0;
        if (i == parts.size()) return false;
        char cmd = 'M';
        for (; i < parts.size(); ++i) {
            const Words p = wordsOf(parts[i]);
            if (p.size() != 2) return false;
            d.cmd(cmd).at(lengthOf(p[0], w, box), lengthOf(p[1], h, box));
            cmd = 'L';
        }
        d.cmd('Z');
    } else if (name == "path") {
        const std::string_view text = parts.back();
        if (parts.size() > 2 || text.size() < 2 || (text.front() != '"' && text.front() != '\'')) {
            // (Commas in the data split it: take the quoted text whole.)
            const size_t a = inner.find_first_of("\"'"), b = inner.find_last_of("\"'");
            if (a == std::string::npos || b <= a) return false;
            out.path = inner.substr(a + 1, b - a - 1);
        } else {
            out.path = std::string(text.substr(1, text.size() - 2));
        }
        return !out.path.empty();
    } else if (name == "shape") {
        if (!ShapeCommands(box, d).run(parts)) return false;
    } else {
        return false;
    }
    out.path = d.take();
    return true;
}

void clipToShape(render::Renderer& renderer, const CssShape& shape, float x, float y) {
    renderer.translate(x, y);
    renderer.clipSvgPath(shape.path, shape.rule);
    renderer.translate(-x, -y);
}

bool hasCornerShape(const htmlayout::css::ComputedStyle& style, const render::Radii& radii) {
    for (int i = 0; i < 4; ++i)
        if (radii.x[i] > 0 && radii.y[i] > 0 && curvature(style, kCornerShapes[i]) != 1) return true;
    return false;
}

std::string cornerShapePath(const htmlayout::css::ComputedStyle& style, float x, float y, float w, float h,
                            const render::Radii& radii) {
    PathText d;
    // Each corner clockwise, from the side before it to the side after: `u` runs
    // back along the first, `v` on along the second, both 0 at the corner.
    struct Corner { float cx, cy, ux, uy, vx, vy; };
    const Corner corners[4] = {{x, y, 0, 1, 1, 0}, {x + w, y, -1, 0, 0, 1}, {x + w, y + h, 0, -1, -1, 0}, {x, y + h, 1, 0, 0, -1}};
    char cmd = 'M';
    for (int i = 0; i < 4; ++i) {
        const Corner& c = corners[i];
        const bool upright = i % 2 == 0;  // the side before it is a vertical one
        const float ru = upright ? radii.y[i] : radii.x[i], rv = upright ? radii.x[i] : radii.y[i];
        const auto put = [&](float u, float v) {
            d.cmd(cmd).at(c.cx + c.ux * u * ru + c.vx * v * rv, c.cy + c.uy * u * ru + c.vy * v * rv);
            cmd = 'L';
        };
        if (!(ru > 0 && rv > 0)) { put(0, 0); continue; }
        const float k = curvature(style, kCornerShapes[i]);
        put(1, 0);
        if (std::isinf(k)) {
            if (k > 0) put(0, 0);
            else put(1, 1);
        } else if (k != 0) {
            // The convex curve with this exponent, measured from the inside of
            // the corner; a negative one is its mirror in the bevel.
            const float power = std::pow(2.0f, std::abs(k));
            constexpr int kSteps = 16;
            for (int s = 1; s < kSteps; ++s) {
                const float a = 1.5707963f * static_cast<float>(s) / kSteps;
                const float p = std::pow(std::cos(a), 2 / power), q = std::pow(std::sin(a), 2 / power);
                if (k > 0) put(1 - q, 1 - p);
                else put(p, q);
            }
        }
        put(0, 1);
    }
    d.cmd('Z');
    return d.take();
}

}  // namespace bro::layout
