#include "layout/css_gradient.h"
#include "layout/draw_traversal_internal.h"

#include <css/value_functions.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <string_view>
#include <utility>

namespace bro::layout {

namespace {

constexpr float kDegree = 3.14159265358979f / 180.0f;

std::vector<std::string> wordsOf(std::string_view s) {
    std::vector<std::string> out;
    for (const std::string_view w : htmlayout::css::topLevelParts(s, ' '))
        if (!w.empty()) out.emplace_back(w);
    return out;
}

bool startsNumber(const std::string& s) {
    if (s.empty()) return false;
    const char c = s[0];
    if ((c >= '0' && c <= '9') || c == '.' || c == '+' || c == '-') return true;
    for (const char* f : {"calc(", "min(", "max(", "clamp("})
        if (s.rfind(f, 0) == 0) return true;
    return false;
}

// Mixed as sRGB, premultiplied (Images 4 §3.5.3); the colours are held linear.
bromath::Color between(const bromath::Color& a, const bromath::Color& b, float t) {
    const float alpha = a.a + (b.a - a.a) * t;
    if (!(alpha > 0)) return {a.r, a.g, a.b, 0.0f};
    const auto mix = [&](float from, float to) {
        const float f = bromath::clinearToSrgb(from) * a.a, e = bromath::clinearToSrgb(to) * b.a;
        return bromath::csrgbToLinear((f + (e - f) * t) / alpha);
    };
    return {mix(a.r, b.r), mix(a.g, b.g), mix(a.b, b.b), alpha};
}

}  // namespace

bool cssAngle(const std::string& word, float& degrees) {
    char* end = nullptr;
    const float v = std::strtof(word.c_str(), &end);
    if (end == word.c_str()) return false;
    const std::string_view unit(end);
    if (unit == "deg" || (unit.empty() && v == 0)) degrees = v;
    else if (unit == "rad") degrees = v / kDegree;
    else if (unit == "grad") degrees = v * 0.9f;
    else if (unit == "turn") degrees = v * 360.0f;
    else return false;
    return true;
}

render::PointF cssPosition(const std::vector<std::string>& words, float freeW, float freeH) {
    float x = freeW * 0.5f, y = freeH * 0.5f;
    const auto horizontal = [](const std::string& w) { return w == "left" || w == "right"; };
    const auto vertical = [](const std::string& w) { return w == "top" || w == "bottom"; };
    if (words.size() >= 3) {
        // Sides, each with the distance from it that may follow.
        for (size_t i = 0; i < words.size(); ++i) {
            const bool h = horizontal(words[i]), v = vertical(words[i]);
            if (!h && !v) continue;
            const float free = h ? freeW : freeH;
            float off = 0;
            if (i + 1 < words.size() && startsNumber(words[i + 1])) off = parseLengthPx(words[i + 1], free);
            const float p = words[i] == "right" || words[i] == "bottom" ? free - off : off;
            (h ? x : y) = p;
        }
        return {x, y};
    }
    const auto along = [&](const std::string& w, float free) {
        if (w == "center") return free * 0.5f;
        if (w == "left" || w == "top") return 0.0f;
        if (w == "right" || w == "bottom") return free;
        return parseLengthPx(w, free);
    };
    if (words.size() == 1) {
        if (vertical(words[0])) y = along(words[0], freeH);
        else x = along(words[0], freeW);
    } else if (words.size() == 2) {
        const bool swapped = vertical(words[0]) || horizontal(words[1]);
        x = along(words[swapped ? 1 : 0], freeW);
        y = along(words[swapped ? 0 : 1], freeH);
    }
    return {std::isfinite(x) ? x : 0.0f, std::isfinite(y) ? y : 0.0f};
}

// What may stand before the colours. False when it is not that: a colour.
bool CssGradient::takePrefix(const std::vector<std::string>& words) {
    static constexpr std::string_view kExtents[] = {"closest-side", "closest-corner", "farthest-side", "farthest-corner"};
    size_t i = 0;
    while (i < words.size()) {
        const std::string& w = words[i];
        if (w == "in" && i + 1 < words.size()) {
            space_ = "in " + words[i + 1];
            i += 2;
            if (i + 1 < words.size() && words[i + 1] == "hue") {
                space_ += " " + words[i] + " hue";
                i += 2;
            }
        } else if (kind_ == Kind::Linear && w == "to") {
            for (++i; i < words.size() && words[i] != "in"; ++i) corner_ += (corner_.empty() ? "" : " ") + words[i];
        } else if (kind_ == Kind::Linear && cssAngle(w, angle_)) {
            ++i;
        } else if (kind_ == Kind::Conic && w == "from" && i + 1 < words.size() && cssAngle(words[i + 1], angle_)) {
            i += 2;
        } else if (kind_ != Kind::Linear && w == "at") {
            for (++i; i < words.size() && words[i] != "in"; ++i) at_.push_back(words[i]);
        } else if (kind_ == Kind::Radial && (w == "circle" || w == "ellipse")) {
            circle_ = w == "circle";
            ++i;
        } else if (kind_ == Kind::Radial && std::find(std::begin(kExtents), std::end(kExtents), w) != std::end(kExtents)) {
            extent_ = w;
            ++i;
        } else if (kind_ == Kind::Radial && startsNumber(w) && radii_.size() < 2) {
            radii_.push_back(w);
            ++i;
        } else {
            return false;
        }
    }
    if (radii_.size() == 1) circle_ = true;
    else if (radii_.size() == 2 && circle_) radii_.resize(1);
    return true;
}

bool CssGradient::parse(const std::string& value, CssGradient& out) {
    out = {};
    const size_t open = value.find('('), close = value.rfind(')');
    if (open == std::string::npos || close == std::string::npos || close < open) return false;
    std::string_view name(value.data(), open);
    if (name.starts_with("-webkit-")) name.remove_prefix(8);
    if (name.starts_with("repeating-")) { out.repeating_ = true; name.remove_prefix(10); }
    if (name == "linear-gradient") out.kind_ = Kind::Linear;
    else if (name == "radial-gradient") out.kind_ = Kind::Radial;
    else if (name == "conic-gradient") { out.kind_ = Kind::Conic; out.angle_ = 0; }
    else return false;

    const std::string_view inner(value.data() + open + 1, close - open - 1);
    const std::vector<std::string_view> parts = htmlayout::css::topLevelParts(inner, ',');
    size_t colors = 0;
    for (size_t i = 0; i < parts.size(); ++i) {
        std::vector<std::string> words = wordsOf(parts[i]);
        if (words.empty()) return false;
        if (i == 0) {
            CssGradient before = out;
            if (out.takePrefix(words)) continue;
            out = std::move(before);
        }
        Item item;
        // A colour, with its positions on either side of it.
        for (std::string& w : words) {
            if (startsNumber(w)) item.positions.push_back(std::move(w));
            else item.color += (item.color.empty() ? "" : " ") + w;
        }
        if (item.positions.size() > 2 || (item.color.empty() && item.positions.size() != 1)) return false;
        if (!item.color.empty()) ++colors;
        out.items_.push_back(std::move(item));
    }
    if (colors == 0 || out.items_.front().color.empty() || out.items_.back().color.empty()) return false;
    if (colors == 1) out.items_.push_back(out.items_.front());
    return true;
}

// The colours along a line `length` long, positions as fractions of it.
bool CssGradient::opaque() const {
    return std::all_of(items_.begin(), items_.end(), [](const Item& item) {
        bromath::Color c;
        return item.color.empty() || (DrawTraversal::tryParseColor(item.color, c) && c.a >= 1.0f);
    });
}

std::vector<render::ColorStop> CssGradient::stops(float length) const {
    struct Place { const Item* item; float at; bool set; bromath::Color color; };
    std::vector<Place> places;
    const auto positionOf = [&](const std::string& w, float& at) {
        float degrees = 0;
        if (kind_ != Kind::Conic) at = parseLengthPx(w, length) / length;
        else if (cssAngle(w, degrees)) at = degrees / 360.0f;
        else at = parseLengthPx(w, 1.0f);
        return std::isfinite(at);
    };
    for (const Item& item : items_) {
        bromath::Color c = cfromColor8({0, 0, 0, 255});
        if (!item.color.empty()) DrawTraversal::tryParseColor(item.color, c);
        if (item.positions.empty()) places.push_back({&item, 0, false, c});
        for (const std::string& w : item.positions) {
            float at = 0;
            const bool ok = positionOf(w, at);
            places.push_back({&item, at, ok, c});
        }
    }
    // The ends stand at the ends, nothing goes back, and what has no place is
    // spread evenly between what has.
    if (!places.front().set) { places.front().at = 0; places.front().set = true; }
    if (!places.back().set) { places.back().at = 1; places.back().set = true; }
    float most = places.front().at;
    for (Place& p : places)
        if (p.set) most = p.at = std::max(p.at, most);
    for (size_t i = 1; i < places.size(); ++i) {
        if (places[i].set) continue;
        size_t next = i;
        while (!places[next].set) ++next;
        const float from = places[i - 1].at, step = (places[next].at - from) / static_cast<float>(next - i + 1);
        for (size_t k = i; k < next; ++k) { places[k].at = from + step * static_cast<float>(k - i + 1); places[k].set = true; }
    }

    const bool mixed = !space_.empty() && space_ != "in srgb";
    std::vector<render::ColorStop> out;
    out.push_back({places.front().at, places.front().color});
    for (size_t i = 1; i < places.size(); ++i) {
        const Place& a = places[i - 1];
        const bool hinted = places[i].item->color.empty();
        const Place& b = places[hinted ? i + 1 : i];
        const float span = b.at - a.at;
        const float hint = hinted && span > 0 ? (places[i].at - a.at) / span : 0.5f;
        if (hinted) ++i;
        if (span > 0 && hint <= 0) out.push_back({a.at, b.color});
        else if (span > 0 && hint >= 1) out.push_back({b.at, a.color});
        else if (span > 0 && (mixed || std::abs(hint - 0.5f) > 1e-4f) && a.item != b.item) {
            // Neither is a straight line in sRGB: enough short ones are.
            constexpr int kSteps = 24;
            const float power = std::log(0.5f) / std::log(hint);
            for (int k = 1; k < kSteps; ++k) {
                const float t = static_cast<float>(k) / kSteps, weight = std::pow(t, power);
                bromath::Color c = between(a.color, b.color, weight);
                if (mixed) {
                    char percent[32];
                    std::snprintf(percent, sizeof percent, " %.4f%%", weight * 100.0f);
                    DrawTraversal::tryParseColor("color-mix(" + space_ + ", " + a.item->color + ", " + b.item->color + percent + ")", c);
                }
                out.push_back({a.at + span * t, c});
            }
        }
        out.push_back({b.at, b.color});
    }
    return out;
}

void CssGradient::radialSize(float cx, float cy, float w, float h, float& rx, float& ry) const {
    if (!radii_.empty()) {
        rx = parseLengthPx(radii_[0], w);
        ry = radii_.size() > 1 ? parseLengthPx(radii_[1], h) : rx;
    } else {
        const bool closest = extent_[0] == 'c', corner = extent_.ends_with("corner");
        const float l = std::abs(cx), r = std::abs(w - cx), t = std::abs(cy), b = std::abs(h - cy);
        const float sx = closest ? std::min(l, r) : std::max(l, r), sy = closest ? std::min(t, b) : std::max(t, b);
        if (circle_) {
            rx = ry = corner ? std::hypot(sx, sy) : closest ? std::min(sx, sy) : std::max(sx, sy);
        } else {
            // A corner's ellipse has the shape of the side's.
            const float k = corner ? std::sqrt(2.0f) : 1.0f;
            rx = sx * k;
            ry = sy * k;
        }
    }
    rx = std::max(rx, 0.001f);
    ry = std::max(ry, 0.001f);
}

void CssGradient::fill(render::Renderer& renderer, float x, float y, float w, float h) const {
    if (items_.size() < 2 || !(w > 0) || !(h > 0)) return;
    if (kind_ == Kind::Linear) {
        float rad = angle_ * kDegree;
        if (!corner_.empty()) {
            const bool top = corner_.find("top") != std::string::npos, bottom = corner_.find("bottom") != std::string::npos;
            const bool left = corner_.find("left") != std::string::npos, right = corner_.find("right") != std::string::npos;
            // Toward a corner: the middle colour runs through the other two.
            if ((top || bottom) && (left || right)) rad = std::atan2(right ? h : -h, top ? w : -w);
            else rad = (top ? 0.0f : right ? 90.0f : left ? 270.0f : 180.0f) * kDegree;
        }
        const float s = std::sin(rad), c = std::cos(rad);
        const float length = std::max(std::abs(w * s) + std::abs(h * c), 0.001f);
        const float dx = s * length / 2, dy = -c * length / 2, cx = x + w / 2, cy = y + h / 2;
        renderer.fillLinearGradient(x, y, w, h, cx - dx, cy - dy, cx + dx, cy + dy, stops(length), repeating_);
        return;
    }
    const render::PointF at = cssPosition(at_, w, h);
    if (kind_ == Kind::Conic) {
        renderer.fillConicGradient(x, y, w, h, x + at.x, y + at.y, angle_, stops(1), repeating_);
        return;
    }
    float rx = 0, ry = 0;
    radialSize(at.x, at.y, w, h, rx, ry);
    renderer.fillRadialGradient(x, y, w, h, x + at.x, y + at.y, rx, ry, stops(rx), repeating_);
}

}  // namespace bro::layout
