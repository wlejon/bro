// Values between two of translate, rotate, scale (CSS Transforms 2) or of the
// offset-* properties (Motion Path 1): `none` is the identity, a missing
// component its default, lengths of different units meet in calc().

#include "dom/motion_path.h"
#include "gfx/path.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <optional>

namespace bro::dom {

namespace {

constexpr double kPi = 3.14159265358979323846;

std::string number(double v) {
    char buf[40];
    std::snprintf(buf, sizeof buf, "%.6g", v);
    return buf;
}

bool dimension(const std::string& word, double& v, std::string& unit) {
    char* end = nullptr;
    v = std::strtod(word.c_str(), &end);
    if (end == word.c_str()) return false;
    unit = end;
    return std::all_of(unit.begin(), unit.end(), [](unsigned char c) { return std::isalpha(c) || c == '%'; });
}

bool isMath(const std::string& w) {
    return w.rfind("calc(", 0) == 0 || w.rfind("min(", 0) == 0 || w.rfind("max(", 0) == 0 || w.rfind("clamp(", 0) == 0;
}

bool mixLength(const std::string& a, const std::string& b, double t, std::string& out) {
    if (a == b) {
        out = a;
        return true;
    }
    double va = 0, vb = 0;
    std::string ua, ub;
    const bool da = dimension(a, va, ua), db = dimension(b, vb, ub);
    if (da && db) {
        if (ua.empty() && va == 0) ua = ub;
        if (ub.empty() && vb == 0) ub = ua;
        if (ua.empty()) ua = "px";
        if (ub.empty()) ub = "px";
        if (ua == ub) out = number(va + (vb - va) * t) + ua;
        else out = "calc(" + number(va * (1 - t)) + ua + " + " + number(vb * t) + ub + ")";
        return true;
    }
    if ((!da && !isMath(a)) || (!db && !isMath(b))) return false;
    out = "calc(" + a + " * " + number(1 - t) + " + " + b + " * " + number(t) + ")";
    return true;
}

bool toDegrees(const std::string& word, double& deg) {
    double v = 0;
    std::string unit;
    if (!dimension(word, v, unit)) return false;
    if (unit == "deg" || (unit.empty() && v == 0)) deg = v;
    else if (unit == "rad") deg = v * 180.0 / kPi;
    else if (unit == "turn") deg = v * 360.0;
    else if (unit == "grad") deg = v * 0.9;
    else return false;
    return true;
}

std::vector<std::string> wordsOf(const std::string& v) {
    if (v == "none") return {};
    return splitValueWords(v);
}

bool mixTranslate(const std::string& from, const std::string& to, double t, std::string& out) {
    std::vector<std::string> a = wordsOf(from), b = wordsOf(to);
    const size_t n = std::max(a.size(), b.size());
    if (n > 3) return false;
    a.resize(n, "0px");
    b.resize(n, "0px");
    out.clear();
    for (size_t i = 0; i < n; ++i) {
        std::string part;
        if (!mixLength(a[i], b[i], t, part)) return false;
        if (i) out += ' ';
        out += part;
    }
    if (n == 0) out = "none";
    return true;
}

bool scaleOf(const std::string& v, double (&s)[3], size_t& count) {
    const std::vector<std::string> w = wordsOf(v);
    if (w.size() > 3) return false;
    count = std::max(count, w.size());
    for (size_t i = 0; i < w.size(); ++i) {
        std::string unit;
        if (!dimension(w[i], s[i], unit) || (!unit.empty() && unit != "%")) return false;
        if (unit == "%") s[i] /= 100.0;
    }
    if (w.size() == 1) s[1] = s[0];
    return true;
}

bool mixScale(const std::string& from, const std::string& to, double t, std::string& out) {
    double a[3] = {1, 1, 1}, b[3] = {1, 1, 1};
    size_t count = 0;
    if (!scaleOf(from, a, count) || !scaleOf(to, b, count)) return false;
    out.clear();
    for (size_t i = 0; i < std::max<size_t>(count, 2); ++i) {
        if (i) out += ' ';
        out += number(a[i] + (b[i] - a[i]) * t);
    }
    return true;
}

struct Rotation {
    double axis[3] = {0, 0, 1};
    double deg = 0;
    bool none = false;
};

bool rotationOf(const std::string& v, Rotation& r) {
    const std::vector<std::string> w = wordsOf(v);
    if (w.empty()) {
        r.none = true;
        return true;
    }
    if (!toDegrees(w.back(), r.deg)) return false;
    if (w.size() == 1) return true;
    if (w.size() == 2) {
        if (w[0] != "x" && w[0] != "y" && w[0] != "z") return false;
        for (int i = 0; i < 3; ++i) r.axis[i] = w[0][0] == "xyz"[i] ? 1 : 0;
        return true;
    }
    if (w.size() != 4) return false;
    double len = 0;
    for (int i = 0; i < 3; ++i) {
        std::string unit;
        if (!dimension(w[i], r.axis[i], unit) || !unit.empty()) return false;
        len += r.axis[i] * r.axis[i];
    }
    len = std::sqrt(len);
    if (len < 1e-9) return false;
    for (double& c : r.axis) c /= len;
    return true;
}

bool mixRotate(const std::string& from, const std::string& to, double t, std::string& out) {
    Rotation a, b;
    if (!rotationOf(from, a) || !rotationOf(to, b)) return false;
    if (a.none && b.none) {
        out = "none";
        return true;
    }
    if (a.none) std::copy(b.axis, b.axis + 3, a.axis);
    if (b.none) std::copy(a.axis, a.axis + 3, b.axis);
    double dot = 0;
    for (int i = 0; i < 3; ++i) dot += a.axis[i] * b.axis[i];
    Rotation r = a;
    if (dot > 1 - 1e-6) {
        r.deg = a.deg + (b.deg - a.deg) * t;
    } else {
        // Different axes: the shortest turn between the two orientations.
        double q[2][4];
        const Rotation* ends[2] = {&a, &b};
        for (int k = 0; k < 2; ++k) {
            const double half = ends[k]->deg * kPi / 360.0;
            for (int i = 0; i < 3; ++i) q[k][i] = ends[k]->axis[i] * std::sin(half);
            q[k][3] = std::cos(half);
        }
        double c = 0;
        for (int i = 0; i < 4; ++i) c += q[0][i] * q[1][i];
        if (c < 0) {
            c = -c;
            for (double& v : q[1]) v = -v;
        }
        const double angle = std::acos(std::min(c, 1.0));
        const double s = std::sin(angle);
        const double wa = s > 1e-6 ? std::sin((1 - t) * angle) / s : 1 - t;
        const double wb = s > 1e-6 ? std::sin(t * angle) / s : t;
        double m[4];
        for (int i = 0; i < 4; ++i) m[i] = q[0][i] * wa + q[1][i] * wb;
        const double sinHalf = std::sqrt(m[0] * m[0] + m[1] * m[1] + m[2] * m[2]);
        r.deg = 2 * std::atan2(sinHalf, m[3]) * 180.0 / kPi;
        if (sinHalf > 1e-9)
            for (int i = 0; i < 3; ++i) r.axis[i] = m[i] / sinHalf;
    }
    if (r.axis[2] > 1 - 1e-9) out = number(r.deg) + "deg";
    else out = number(r.axis[0]) + " " + number(r.axis[1]) + " " + number(r.axis[2]) + " " + number(r.deg) + "deg";
    return true;
}

bool offsetRotation(const std::string& v, bool& along, double& deg) {
    along = false;
    deg = 0;
    for (const std::string& w : splitValueWords(v)) {
        double d = 0;
        if (w == "auto") along = true;
        else if (w == "reverse") { along = true; deg += 180; }
        else if (toDegrees(w, d)) deg += d;
        else return false;
    }
    return true;
}

// A <position> as two lengths from the top left.
bool positionPair(const std::vector<std::string>& w, std::string (&out)[2]) {
    out[0] = out[1] = "50%";
    auto edge = [](const std::string& s) -> const char* {
        if (s == "left" || s == "top") return "0%";
        if (s == "right" || s == "bottom") return "100%";
        if (s == "center") return "50%";
        return nullptr;
    };
    auto vertical = [](const std::string& s) { return s == "top" || s == "bottom"; };
    auto horizontal = [](const std::string& s) { return s == "left" || s == "right"; };
    auto plain = [&](const std::string& s) { return edge(s) ? std::string(edge(s)) : s; };
    if (w.empty() || w.size() > 4) return false;
    if (w[0] == "auto" || w[0] == "normal") return false;
    if (w.size() == 1) {
        out[vertical(w[0]) ? 1 : 0] = plain(w[0]);
        return true;
    }
    if (w.size() == 2) {
        const bool swapped = vertical(w[0]) || horizontal(w[1]);
        out[0] = plain(w[swapped ? 1 : 0]);
        out[1] = plain(w[swapped ? 0 : 1]);
        return true;
    }
    for (size_t i = 0; i < w.size(); ++i) {
        const char* e = edge(w[i]);
        if (!e) return false;
        if (w[i] == "center") continue;
        std::string& axis = out[vertical(w[i]) ? 1 : 0];
        axis = e;
        if (i + 1 < w.size() && !edge(w[i + 1])) {
            const bool fromEnd = w[i] == "right" || w[i] == "bottom";
            axis = fromEnd ? "calc(100% - " + w[i + 1] + ")" : w[i + 1];
            ++i;
        }
    }
    return true;
}

bool mixPosition(const std::vector<std::string>& from, const std::vector<std::string>& to, double t, std::string& out) {
    std::string a[2], b[2], x, y;
    if (!positionPair(from, a) || !positionPair(to, b)) return false;
    if (!mixLength(a[0], b[0], t, x) || !mixLength(a[1], b[1], t, y)) return false;
    out = x + " " + y;
    return true;
}

// The outline of a path("...") value.
std::optional<gfx::Path> pathOf(const std::string& v) {
    if (v.rfind("path(", 0) != 0) return std::nullopt;
    const size_t open = v.find_first_of("\"'");
    if (open == std::string::npos) return std::nullopt;
    const size_t close = v.find(v[open], open + 1);
    if (close == std::string::npos) return std::nullopt;
    return gfx::parseSvgPath(std::string_view(v).substr(open + 1, close - open - 1));
}

struct Ray {
    double deg = 0;
    std::string rest;                // the size and `contain`
    std::vector<std::string> at;
};

bool rayOf(const std::string& v, Ray& r) {
    if (v.rfind("ray(", 0) != 0) return false;
    const size_t close = v.rfind(')');
    if (close == std::string::npos) return false;
    bool position = false, contain = false;
    std::string size = "closest-side";
    for (const std::string& w : splitValueWords(std::string_view(v).substr(4, close - 4))) {
        if (position) r.at.push_back(w);
        else if (w == "at") position = true;
        else if (w == "contain") contain = true;
        else if (!toDegrees(w, r.deg)) size = w;
    }
    r.rest = contain ? size + " contain" : size;
    return true;
}

bool mixPath(const std::string& from, const std::string& to, double t, std::string& out) {
    Ray ra, rb;
    if (rayOf(from, ra) && rayOf(to, rb)) {
        if (ra.rest != rb.rest || ra.at.empty() != rb.at.empty()) return false;
        std::string at;
        if (!ra.at.empty()) {
            if (!mixPosition(ra.at, rb.at, t, at)) return false;
            at = " at " + at;
        }
        out = "ray(" + number(ra.deg + (rb.deg - ra.deg) * t) + "deg " + ra.rest + at + ")";
        return true;
    }
    const std::optional<gfx::Path> a = pathOf(from), b = pathOf(to);
    if (!a || !b || !std::ranges::equal(a->verbs(), b->verbs())) return false;
    const float k = static_cast<float>(t);
    gfx::Path p;
    size_t i = 0;
    auto next = [&] {
        const gfx::Point q = gfx::lerp(a->points()[i], b->points()[i], k);
        ++i;
        return q;
    };
    for (gfx::Path::Verb verb : a->verbs()) {
        switch (verb) {
            case gfx::Path::Verb::Move: p.moveTo(next()); break;
            case gfx::Path::Verb::Line: p.lineTo(next()); break;
            case gfx::Path::Verb::Quad: {
                const gfx::Point c = next();
                p.quadTo(c, next());
                break;
            }
            case gfx::Path::Verb::Cubic: {
                const gfx::Point c1 = next(), c2 = next();
                p.cubicTo(c1, c2, next());
                break;
            }
            case gfx::Path::Verb::Close: p.close(); break;
        }
    }
    out = "path(\"" + gfx::toSvgPath(p) + "\")";
    return true;
}

}  // namespace

bool isMotionProperty(const std::string& property) {
    return property == "translate" || property == "rotate" || property == "scale" ||
           (property.rfind("offset-", 0) == 0 &&
            (property == "offset-path" || property == "offset-distance" || property == "offset-rotate" ||
             property == "offset-anchor" || property == "offset-position"));
}

bool interpolateMotionValue(const std::string& property, const std::string& from, const std::string& to, float t,
                            std::string& out) {
    if (property == "translate") return mixTranslate(from, to, t, out);
    if (property == "scale") return mixScale(from, to, t, out);
    if (property == "rotate") return mixRotate(from, to, t, out);
    if (property == "offset-path") return mixPath(from, to, t, out);
    if (property == "offset-distance") return mixLength(from, to, t, out);
    if (property == "offset-rotate") {
        bool alongA = false, alongB = false;
        double a = 0, b = 0;
        if (!offsetRotation(from, alongA, a) || !offsetRotation(to, alongB, b) || alongA != alongB) return false;
        out = (alongA ? "auto " : "") + number(a + (b - a) * t) + "deg";
        return true;
    }
    return mixPosition(splitValueWords(from), splitValueWords(to), t, out);
}

} // namespace bro::dom
