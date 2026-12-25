#include "dom/svg_animation_values.h"

#include "css/color.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <initializer_list>

namespace bro::dom {

namespace {

bool isSpace(char c) { return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f'; }

bool sameNoCase(std::string_view a, std::string_view b) {
    if (a.size() != b.size()) return false;
    for (size_t i = 0; i < a.size(); ++i)
        if (std::tolower(static_cast<unsigned char>(a[i])) != std::tolower(static_cast<unsigned char>(b[i])))
            return false;
    return true;
}

// A number at `i`, which moves past it. Two numbers may touch ("1-2", ".5.5").
bool numberAt(std::string_view s, size_t& i, double& out) {
    size_t p = i;
    if (p < s.size() && (s[p] == '+' || s[p] == '-')) ++p;
    const size_t digits = p;
    while (p < s.size() && std::isdigit(static_cast<unsigned char>(s[p]))) ++p;
    size_t count = p - digits;
    if (p < s.size() && s[p] == '.') {
        const size_t dot = p++;
        while (p < s.size() && std::isdigit(static_cast<unsigned char>(s[p]))) ++p;
        count += p - dot - 1;
    }
    if (count == 0) return false;
    if (p < s.size() && (s[p] == 'e' || s[p] == 'E')) {
        size_t q = p + 1;
        if (q < s.size() && (s[q] == '+' || s[q] == '-')) ++q;
        const size_t exp = q;
        while (q < s.size() && std::isdigit(static_cast<unsigned char>(s[q]))) ++q;
        if (q > exp) p = q;   // (else it is a unit: 2em)
    }
    out = std::strtod(std::string(s.substr(i, p - i)).c_str(), nullptr);
    i = p;
    return std::isfinite(out);
}

void skipSeparators(std::string_view s, size_t& i) {
    while (i < s.size() && (isSpace(s[i]) || s[i] == ',')) ++i;
}

// An absolute or font-relative unit in user units; false for one kept as it is.
bool unitFactor(std::string_view unit, double fontSize, double& factor) {
    if (unit.empty() || sameNoCase(unit, "px")) { factor = 1; return true; }
    if (sameNoCase(unit, "in")) { factor = 96; return true; }
    if (sameNoCase(unit, "cm")) { factor = 96 / 2.54; return true; }
    if (sameNoCase(unit, "mm")) { factor = 96 / 25.4; return true; }
    if (sameNoCase(unit, "q")) { factor = 96 / 101.6; return true; }
    if (sameNoCase(unit, "pt")) { factor = 96.0 / 72; return true; }
    if (sameNoCase(unit, "pc")) { factor = 16; return true; }
    if (sameNoCase(unit, "em")) { factor = fontSize; return true; }
    if (sameNoCase(unit, "ex")) { factor = fontSize * 0.5; return true; }
    return false;
}

bool parseNumbers(std::string_view s, double fontSize, SmilValue& out) {
    size_t i = 0;
    skipSeparators(s, i);
    while (i < s.size()) {
        double v = 0;
        if (!numberAt(s, i, v)) return false;
        const size_t from = i;
        while (i < s.size() && (std::isalpha(static_cast<unsigned char>(s[i])) || s[i] == '%')) ++i;
        const std::string_view unit = s.substr(from, i - from);
        double factor = 1;
        const bool absolute = unitFactor(unit, fontSize, factor);
        out.n.push_back(v * factor);
        out.units.push_back(absolute ? std::string() : std::string(unit));
        if (i < s.size() && !isSpace(s[i]) && s[i] != ',' && s[i] != '-' && s[i] != '+' && s[i] != '.' &&
            !std::isdigit(static_cast<unsigned char>(s[i])))
            return false;
        skipSeparators(s, i);
    }
    out.kind = SmilValue::Kind::Numbers;
    return !out.n.empty();
}

int pathArity(char upper) {
    switch (upper) {
        case 'M': case 'L': case 'T': return 2;
        case 'H': case 'V': return 1;
        case 'S': case 'Q': return 4;
        case 'C': return 6;
        case 'A': return 7;
        case 'Z': return 0;
        default: return -1;
    }
}

// Path data as absolute commands, one letter for each set of arguments.
bool parsePath(std::string_view s, SmilValue& out) {
    size_t i = 0;
    char letter = 0;
    double x = 0, y = 0, startX = 0, startY = 0;
    for (;;) {
        skipSeparators(s, i);
        if (i >= s.size()) break;
        if (std::isalpha(static_cast<unsigned char>(s[i]))) {
            letter = s[i++];
        } else if (letter == 0 || letter == 'Z' || letter == 'z') {
            return false;
        } else if (letter == 'M') {
            letter = 'L';   // coordinates after a moveto's are linetos
        } else if (letter == 'm') {
            letter = 'l';
        }
        const char upper = static_cast<char>(std::toupper(static_cast<unsigned char>(letter)));
        const bool relative = letter != upper;
        const int arity = pathArity(upper);
        if (arity < 0 || (out.commands.empty() && upper != 'M')) return false;
        double a[7] = {};
        for (int k = 0; k < arity; ++k) {
            skipSeparators(s, i);
            if (upper == 'A' && (k == 3 || k == 4)) {   // a flag is one digit: "a1 1 0 01 5 5"
                if (i >= s.size() || (s[i] != '0' && s[i] != '1')) return false;
                a[k] = s[i++] - '0';
            } else if (!numberAt(s, i, a[k])) {
                return false;
            }
        }
        if (relative) {
            if (upper == 'H') a[0] += x;
            else if (upper == 'V') a[0] += y;
            else if (upper == 'A') { a[5] += x; a[6] += y; }
            else for (int k = 0; k + 1 < arity; k += 2) { a[k] += x; a[k + 1] += y; }
        }
        if (upper == 'Z') { x = startX; y = startY; }
        else if (upper == 'H') x = a[0];
        else if (upper == 'V') y = a[0];
        else { x = a[arity - 2]; y = a[arity - 1]; }
        if (upper == 'M') { startX = x; startY = y; }
        out.commands += upper;
        out.n.insert(out.n.end(), a, a + arity);
    }
    out.kind = SmilValue::Kind::Path;
    return !out.commands.empty();
}

bool parseColor(std::string_view s, std::string_view currentColor, SmilValue& out) {
    if (sameNoCase(s, "currentcolor") && !sameNoCase(currentColor, "currentcolor")) s = currentColor;
    if (s.empty() || sameNoCase(s, "none") || sameNoCase(s, "currentcolor") || sameNoCase(s, "inherit")) return false;
    htmlayout::css::Color c;
    if (!htmlayout::css::tryParseColor(std::string(s), c)) return false;
    out.n = {c.r / 255.0, c.g / 255.0, c.b / 255.0, c.a / 255.0};
    out.kind = SmilValue::Kind::Color;
    return true;
}

// The flags of an arc step where the numbers around them move.
bool isArcFlag(const SmilValue& v, size_t index) {
    if (v.kind != SmilValue::Kind::Path) return false;
    size_t at = 0;
    for (const char c : v.commands) {
        const size_t arity = static_cast<size_t>(pathArity(c));
        if (index < at + arity) return c == 'A' && (index - at == 3 || index - at == 4);
        at += arity;
    }
    return false;
}

} // namespace

std::string smilNumber(double v) {
    if (!std::isfinite(v)) return "0";
    if (std::fabs(v) < 1e-9) return "0";
    char buf[40];
    std::snprintf(buf, sizeof buf, "%.8g", v);
    return buf;
}

std::string SmilValue::toString() const {
    std::string out;
    switch (kind) {
        case Kind::Text:
            return text;
        case Kind::Numbers:
            for (size_t i = 0; i < n.size(); ++i) {
                if (i) out += ' ';
                out += smilNumber(n[i]);
                out += units[i];
            }
            return out;
        case Kind::Color: {
            const auto byte = [](double v) { return static_cast<int>(std::lround(std::clamp(v, 0.0, 1.0) * 255.0)); };
            char buf[80];
            const double alpha = std::clamp(n[3], 0.0, 1.0);
            if (alpha >= 1.0) std::snprintf(buf, sizeof buf, "rgb(%d, %d, %d)", byte(n[0]), byte(n[1]), byte(n[2]));
            else std::snprintf(buf, sizeof buf, "rgba(%d, %d, %d, %.6g)", byte(n[0]), byte(n[1]), byte(n[2]), alpha);
            return buf;
        }
        case Kind::Path: {
            size_t at = 0;
            for (const char c : commands) {
                out += c;
                const int arity = pathArity(c);
                for (int k = 0; k < arity; ++k) {
                    if (k) out += ' ';
                    out += c == 'A' && (k == 3 || k == 4) ? (n[at] >= 0.5 ? "1" : "0") : smilNumber(n[at]);
                    ++at;
                }
            }
            return out;
        }
    }
    return out;
}

SmilType smilTypeOf(std::string_view a) {
    if (a == "d" || a == "path") return SmilType::Path;
    for (std::string_view c : {"fill", "stroke", "color", "stop-color", "flood-color", "lighting-color"})
        if (a == c) return SmilType::Color;
    for (std::string_view t : {"class", "href", "xlink:href", "in", "in2", "result", "type", "mode", "operator",
                               "display", "visibility", "id"})
        if (a == t) return SmilType::Text;
    return SmilType::Any;
}

SmilValue parseSmilValue(std::string_view raw, SmilType type, double fontSize, std::string_view currentColor) {
    const std::string_view s = smilTrim(raw);
    SmilValue out;
    bool ok = false;
    if (type == SmilType::Path) ok = parsePath(s, out);
    else if (type == SmilType::Color) ok = parseColor(s, currentColor, out);
    else if (type == SmilType::Any) ok = parseNumbers(s, fontSize, out);
    if (ok) return out;
    out = SmilValue{};
    out.text = std::string(s);
    return out;
}

bool smilCompatible(SmilValue& a, SmilValue& b) {
    if (a.kind != b.kind || !a.numeric() || a.n.size() != b.n.size() || a.commands != b.commands) return false;
    if (a.kind != SmilValue::Kind::Numbers) return true;
    for (size_t i = 0; i < a.n.size(); ++i) {
        if (a.units[i] == b.units[i]) continue;
        if (a.units[i].empty() && a.n[i] == 0) a.units[i] = b.units[i];
        else if (b.units[i].empty() && b.n[i] == 0) b.units[i] = a.units[i];
        else if (a.n[i] == 0) a.units[i] = b.units[i];
        else if (b.n[i] == 0) b.units[i] = a.units[i];
        else return false;
    }
    return true;
}

SmilValue smilBlend(const SmilValue& a, const SmilValue& b, double t) {
    if (!a.numeric() || a.n.size() != b.n.size()) return t < 0.5 ? a : b;
    SmilValue out = a;
    for (size_t i = 0; i < out.n.size(); ++i)
        out.n[i] = isArcFlag(a, i) ? (t < 0.5 ? a.n[i] : b.n[i]) : a.n[i] + (b.n[i] - a.n[i]) * t;
    return out;
}

SmilValue smilAdd(SmilValue a, SmilValue b, double times) {
    if (!smilCompatible(a, b)) return a.numeric() || !b.numeric() ? a : b;
    for (size_t i = 0; i < a.n.size(); ++i) {
        // Colours add as light does; how opaque the sum is stays the first's.
        if (a.kind == SmilValue::Kind::Color && i == 3) continue;
        if (!isArcFlag(a, i)) a.n[i] += b.n[i] * times;
    }
    return a;
}

double smilDistance(const SmilValue& a, const SmilValue& b) {
    if (!a.numeric() || a.n.size() != b.n.size()) return -1;
    double sum = 0;
    for (size_t i = 0; i < a.n.size(); ++i) {
        const double d = b.n[i] - a.n[i];
        sum += d * d;
    }
    return std::sqrt(sum);
}

std::string_view smilTrim(std::string_view s) {
    while (!s.empty() && isSpace(s.front())) s.remove_prefix(1);
    while (!s.empty() && isSpace(s.back())) s.remove_suffix(1);
    return s;
}

std::vector<std::string> smilSplit(std::string_view s, char sep) {
    std::vector<std::string> out;
    size_t from = 0;
    for (size_t i = 0; i <= s.size(); ++i) {
        if (i < s.size() && s[i] != sep) continue;
        out.emplace_back(smilTrim(s.substr(from, i - from)));
        from = i + 1;
    }
    if (!out.empty() && out.back().empty()) out.pop_back();
    return out;
}

std::vector<double> smilNumbers(std::string_view s) {
    std::vector<double> out;
    size_t i = 0;
    for (skipSeparators(s, i); i < s.size(); skipSeparators(s, i)) {
        double v = 0;
        if (!numberAt(s, i, v)) break;
        out.push_back(v);
    }
    return out;
}

bool smilOnlyNumbers(std::string_view s, std::vector<double>& out) {
    out.clear();
    size_t i = 0;
    for (skipSeparators(s, i); i < s.size(); skipSeparators(s, i)) {
        double v = 0;
        if (!numberAt(s, i, v)) return false;
        out.push_back(v);
    }
    return !out.empty();
}

bool smilLegal(const SmilValue& v, SmilType type, std::string_view attribute) {
    if (v.numeric()) return true;
    const std::string_view t = v.text;
    const auto oneOf = [](std::string_view s, std::initializer_list<std::string_view> words) {
        return std::any_of(words.begin(), words.end(), [s](std::string_view w) { return sameNoCase(s, w); });
    };
    if (type == SmilType::Path) return t.empty() || sameNoCase(t, "none");
    if (type == SmilType::Color)
        return t.find('(') != std::string_view::npos ||
               oneOf(t, {"none", "currentcolor", "inherit", "initial", "unset", "context-fill", "context-stroke"});
    if (type != SmilType::Any ||
        !oneOf(attribute, {"x", "y", "width", "height", "cx", "cy", "r", "rx", "ry", "x1", "y1", "x2", "y2", "fx", "fy",
                           "fr", "dx", "dy", "points", "viewbox", "offset", "startoffset", "textlength", "pathlength",
                           "markerwidth", "markerheight", "refx", "refy", "stddeviation", "basefrequency", "numoctaves",
                           "seed", "k1", "k2", "k3", "k4", "scale", "slope", "intercept", "amplitude", "exponent",
                           "surfacescale", "diffuseconstant", "specularconstant", "specularexponent", "azimuth",
                           "elevation", "z", "order", "kernelmatrix", "divisor", "bias", "targetx", "targety", "radius",
                           "stroke-width", "stroke-miterlimit", "opacity", "fill-opacity", "stroke-opacity",
                           "stop-opacity", "flood-opacity"}))
        return true;
    return t.find('(') != std::string_view::npos || oneOf(t, {"auto", "inherit", "initial", "unset"});
}

bool parseSmilClock(std::string_view raw, double& ms) {
    std::string_view s = smilTrim(raw);
    if (s.empty()) return false;
    const auto digits = [](std::string_view d) {
        return !d.empty() && std::all_of(d.begin(), d.end(), [](unsigned char c) { return std::isdigit(c) != 0; });
    };
    if (s.find(':') != std::string_view::npos) {
        // hh:mm:ss.fff or mm:ss.fff: minutes and seconds in two digits each.
        std::vector<std::string_view> parts;
        for (size_t from = 0;;) {
            const size_t colon = s.find(':', from);
            parts.push_back(s.substr(from, colon == std::string_view::npos ? colon : colon - from));
            if (colon == std::string_view::npos) break;
            from = colon + 1;
        }
        if (parts.size() > 3) return false;
        double total = 0;
        for (size_t k = 0; k < parts.size(); ++k) {
            std::string_view whole = parts[k];
            if (const size_t dot = whole.find('.'); dot != std::string_view::npos) {
                if (k + 1 != parts.size() || !digits(whole.substr(dot + 1))) return false;
                whole = whole.substr(0, dot);
            }
            const double v = std::strtod(std::string(parts[k]).c_str(), nullptr);
            const bool hours = k == 0 && parts.size() == 3;
            if (!digits(whole) || (!hours && (whole.size() != 2 || v >= 60))) return false;
            total = total * 60 + v;
        }
        ms = total * 1000;
        return true;
    }
    size_t i = 0;
    double v = 0;
    if (!numberAt(s, i, v) || s[i - 1] == '.') return false;
    const std::string_view unit = s.substr(i);
    if (unit.empty() || unit == "s") ms = v * 1000;
    else if (unit == "ms") ms = v;
    else if (unit == "min") ms = v * 60000;
    else if (unit == "h") ms = v * 3600000;
    else return false;
    return true;
}

} // namespace bro::dom
