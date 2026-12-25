// Interpolation of transform lists (CSS Transforms 2, "Interpolation of
// Transforms"): the shorter list is filled up with functions that do nothing,
// pairs that share a primitive blend argument by argument, and everything from
// the first pair that does not is blended as one matrix.

#include "dom/css_interpolation.h"
#include "dom/css_transform_matrix.h"
#include "dom/length_sum.h"

#include <css/math_functions.h>
#include <css/value_functions.h>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <initializer_list>
#include <optional>
#include <string_view>

namespace bro::dom {

namespace {

constexpr double kPi = 3.14159265358979323846;

std::string num(double v) { return htmlayout::css::cssNumber(std::abs(v) < 5e-7 ? 0.0 : v); }

// An argument: a number with its unit, or a math function as it is written.
struct Arg {
    double v = 0;
    std::string unit;
    std::string math;

    std::string text() const { return math.empty() ? num(v) + unit : math; }
    bool isZero() const { return math.empty() && v == 0; }
};

struct Function {
    std::string name;
    std::vector<Arg> args;

    std::string text() const {
        std::string out = name + "(";
        for (size_t i = 0; i < args.size(); ++i) out += (i ? ", " : "") + args[i].text();
        return out + ")";
    }
};

std::string_view trimmed(std::string_view s) {
    while (!s.empty() && std::isspace(static_cast<unsigned char>(s.front()))) s.remove_prefix(1);
    while (!s.empty() && std::isspace(static_cast<unsigned char>(s.back()))) s.remove_suffix(1);
    return s;
}

bool parseArg(std::string_view word, Arg& out) {
    const std::string s(trimmed(word));
    if (s.empty()) return false;
    if (s == "none" || s.back() == ')') {
        const std::optional<LengthSum> sum = parseLengthSum(s);
        if (sum && !sum->hasPercent) {
            out.v = sum->px;
            out.unit = "px";
        } else {
            out.math = s;
        }
        return true;
    }
    char* end = nullptr;
    out.v = std::strtod(s.c_str(), &end);
    if (end == s.c_str() || !std::isfinite(out.v)) return false;
    out.unit = end;
    return std::all_of(out.unit.begin(), out.unit.end(),
                       [](unsigned char c) { return std::isalpha(c) != 0 || c == '%'; });
}

bool parseList(const std::string& value, std::vector<Function>& out) {
    if (value.empty() || value == "none") return true;
    size_t at = 0;
    while (true) {
        while (at < value.size() && std::isspace(static_cast<unsigned char>(value[at]))) ++at;
        if (at >= value.size()) return true;
        const size_t open = value.find('(', at);
        if (open == std::string::npos) return false;
        Function f;
        f.name = std::string(trimmed(std::string_view(value).substr(at, open - at)));
        int depth = 0;
        size_t close = open;
        for (; close < value.size(); ++close) {
            if (value[close] == '(') ++depth;
            else if (value[close] == ')' && --depth == 0) break;
        }
        if (close >= value.size()) return false;
        for (const std::string_view word :
             htmlayout::css::topLevelParts(std::string_view(value).substr(open + 1, close - open - 1), ',')) {
            Arg a;
            if (!parseArg(word, a)) return false;
            f.args.push_back(std::move(a));
        }
        if (f.name.empty() || f.args.empty()) return false;
        out.push_back(std::move(f));
        at = close + 1;
    }
}

bool isMatrix(const Function& f) { return f.name == "matrix" || f.name == "matrix3d"; }

// `f` with the arguments it does nothing with.
Function identityOf(const Function& f) {
    Function id = f;
    if (isMatrix(f)) {
        const size_t step = f.name == "matrix" ? 3 : 5;
        for (size_t i = 0; i < id.args.size(); ++i) id.args[i] = Arg{i % step == 0 && i < step * 4 ? 1.0 : 0.0, {}, {}};
        if (f.name == "matrix")
            for (size_t i = 4; i < id.args.size(); ++i) id.args[i].v = 0;  // the translation
        return id;
    }
    if (f.name == "perspective") {
        id.args = {Arg{0, {}, "none"}};
        return id;
    }
    const double one = f.name.starts_with("scale") ? 1 : 0;
    // A rotation about an axis keeps the axis.
    for (size_t i = f.name == "rotate3d" ? 3 : 0; i < id.args.size(); ++i) {
        Arg& a = id.args[i];
        a.v = one;
        if (one == 1) a.unit.clear();
        else if (!a.math.empty()) a.unit = "px";
        a.math.clear();
    }
    return id;
}

double degreesOf(const Arg& a) {
    if (a.unit == "rad") return a.v * 180.0 / kPi;
    if (a.unit == "turn") return a.v * 360.0;
    if (a.unit == "grad") return a.v * 0.9;
    return a.v;
}

// Between two lengths or percentages.
Arg mixLength(const Arg& a, const Arg& b, double t) {
    Arg out;
    if (a.math.empty() && b.math.empty() && (a.unit == b.unit || a.isZero() || b.isZero())) {
        // (`0px` with `50%` is a share of the box only.)
        out.v = a.v + (b.v - a.v) * t;
        out.unit = a.isZero() && !b.unit.empty() ? b.unit : a.unit;
        if (out.unit.empty()) out.unit = "px";
        return out;
    }
    const std::optional<LengthSum> x = parseLengthSum(a.text()), y = parseLengthSum(b.text());
    if (x && y) {
        const LengthSum sum = mixLengthSums(*x, *y, t);
        if (sum.hasPercent) {
            out.math = sum.text();
        } else {
            out.v = sum.px;
            out.unit = "px";
        }
        return out;
    }
    out.math = "calc(" + a.text() + " * " + num(1 - t) + " + " + b.text() + " * " + num(t) + ")";
    return out;
}

bool allNumbers(const Function& f) {
    return std::all_of(f.args.begin(), f.args.end(), [](const Arg& a) { return a.math.empty(); });
}

enum class Primitive { None, Translate, Scale, Rotate, Skew, Perspective };

Primitive primitiveOf(const std::string& name) {
    if (name.starts_with("translate")) return Primitive::Translate;
    if (name.starts_with("scale")) return Primitive::Scale;
    if (name.starts_with("rotate")) return Primitive::Rotate;
    if (name.starts_with("skew")) return Primitive::Skew;
    return name == "perspective" ? Primitive::Perspective : Primitive::None;
}

// The arguments along x, y and z, those left out as the function has them.
void axesOf(const Function& f, Arg (&axes)[3], double none) {
    for (Arg& a : axes) a = Arg{none, {}, {}};
    const char last = f.name.back();
    if (last == 'X' || last == 'Y' || last == 'Z') {
        axes[last - 'X'] = f.args[0];
        return;
    }
    for (size_t i = 0; i < std::min<size_t>(f.args.size(), 3); ++i) axes[i] = f.args[i];
    if (f.name == "scale" && f.args.size() == 1) axes[1] = f.args[0];
}

bool isSolid(const Function& f) { return f.name.ends_with("3d") || f.name.ends_with('Z'); }

double numberOf(const Arg& a) { return a.unit == "%" ? a.v / 100 : a.v; }

bool rotationOf(const Function& f, AxisAngle& r) {
    r = AxisAngle{};
    if (f.name == "rotate3d") {
        if (f.args.size() != 4) return false;
        const double x = f.args[0].v, y = f.args[1].v, z = f.args[2].v;
        const double len = std::sqrt(x * x + y * y + z * z);
        if (len == 0) return true;  // about no axis it does nothing
        r.axis[0] = x / len;
        r.axis[1] = y / len;
        r.axis[2] = z / len;
        r.degrees = degreesOf(f.args[3]);
        return true;
    }
    if (f.name == "rotateX" || f.name == "rotateY") {
        r.axis[2] = 0;
        r.axis[f.name == "rotateX" ? 0 : 1] = 1;
    }
    r.degrees = degreesOf(f.args[0]);
    return true;
}

// The distance's inverse, which is what a perspective's matrix holds.
double nearness(const Function& f) {
    const Arg& a = f.args[0];
    // (Anything nearer than a pixel is as if it were one.)
    return a.math.empty() ? 1 / std::max(a.v, 1.0) : 0;
}

std::string call(const char* name, std::initializer_list<std::string> args) {
    std::string out = std::string(name) + "(";
    for (const std::string& a : args) out += (out.back() == '(' ? "" : ", ") + a;
    return out + ")";
}

// A pair that shares a primitive. False when it does not.
bool mixPair(const Function& a, const Function& b, double t, std::string& out) {
    const Primitive kind = primitiveOf(a.name);
    if (kind == Primitive::None || kind != primitiveOf(b.name)) return false;
    const auto mix = [t](double x, double y) { return x + (y - x) * t; };
    const bool solid = isSolid(a) || isSolid(b);
    // `scaleX(2)` with another is still a scaleX().
    const bool one = a.name == b.name && a.args.size() == 1 && b.args.size() == 1;

    if (kind == Primitive::Translate) {
        if (one) {
            out = call(a.name.c_str(), {mixLength(a.args[0], b.args[0], t).text()});
            return true;
        }
        Arg x[3], y[3];
        axesOf(a, x, 0);
        axesOf(b, y, 0);
        const std::string tx = mixLength(x[0], y[0], t).text();
        const Arg down = mixLength(x[1], y[1], t);
        const std::string ty = down.text();
        if (solid) out = call("translate3d", {tx, ty, mixLength(x[2], y[2], t).text()});
        else if (std::abs(down.v) < 5e-7 && down.math.empty()) out = call("translate", {tx});
        else out = call("translate", {tx, ty});
        return true;
    }

    if (kind == Primitive::Perspective) {
        const double inverse = mix(nearness(a), nearness(b));
        out = inverse > 1e-9 ? "perspective(" + num(1 / inverse) + "px)" : "perspective(none)";
        return true;
    }

    if (!allNumbers(a) || !allNumbers(b)) return false;

    if (kind == Primitive::Scale) {
        if (one) {
            out = call(a.name.c_str(), {num(mix(numberOf(a.args[0]), numberOf(b.args[0])))});
            return true;
        }
        Arg x[3], y[3];
        axesOf(a, x, 1);
        axesOf(b, y, 1);
        std::string s[3];
        for (int i = 0; i < 3; ++i) s[i] = num(mix(numberOf(x[i]), numberOf(y[i])));
        if (solid) out = call("scale3d", {s[0], s[1], s[2]});
        else if (s[0] == s[1]) out = call("scale", {s[0]});
        else out = call("scale", {s[0], s[1]});
        return true;
    }

    if (one && a.name != "rotate3d") {
        const Arg &x = a.args[0], &y = b.args[0];
        out = call(a.name.c_str(), {x.unit == y.unit ? Arg{mix(x.v, y.v), x.unit, {}}.text()
                                                     : num(mix(degreesOf(x), degreesOf(y))) + "deg"});
        return true;
    }

    if (kind == Primitive::Rotate) {
        AxisAngle x, y;
        if (!rotationOf(a, x) || !rotationOf(b, y)) return false;
        const AxisAngle r = mixRotations(x, y, t);
        out = call("rotate3d", {num(r.axis[0]), num(r.axis[1]), num(r.axis[2]), num(r.degrees) + "deg"});
        return true;
    }

    double p[2] = {0, 0}, q[2] = {0, 0};
    const auto anglesOf = [](const Function& f, double (&d)[2]) {
        if (f.name == "skewY") d[1] = degreesOf(f.args[0]);
        else for (size_t i = 0; i < std::min<size_t>(f.args.size(), 2); ++i) d[i] = degreesOf(f.args[i]);
    };
    anglesOf(a, p);
    anglesOf(b, q);
    out = call("skew", {num(mix(p[0], q[0])) + "deg", num(mix(p[1], q[1])) + "deg"});
    return true;
}

}  // namespace

bool interpolateTransformLists(const std::string& from, const std::string& to, float progress, std::string& out) {
    std::vector<Function> a, b;
    if (!parseList(from, a) || !parseList(to, b)) return false;
    if (a.empty() && b.empty()) {
        out = "none";
        return true;
    }
    while (a.size() < b.size()) a.push_back(identityOf(b[a.size()]));
    while (b.size() < a.size()) b.push_back(identityOf(a[b.size()]));

    const double t = progress;
    std::string result;
    for (size_t i = 0; i < a.size(); ++i) {
        std::string piece;
        bool last = false;
        if (isMatrix(a[i]) && isMatrix(b[i])) {
            if (!mixTransformMatrices(a[i].text(), b[i].text(), t, piece)) return false;
        } else if (!mixPair(a[i], b[i], t, piece)) {
            std::string restA, restB;
            for (size_t k = i; k < a.size(); ++k) {
                restA += a[k].text() + " ";
                restB += b[k].text() + " ";
            }
            if (!mixTransformMatrices(restA, restB, t, piece)) return false;
            last = true;
        }
        if (!result.empty()) result += ' ';
        result += piece;
        if (last) break;
    }
    out = std::move(result);
    return true;
}

}  // namespace bro::dom
