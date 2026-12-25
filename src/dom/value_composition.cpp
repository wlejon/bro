#include "dom/value_composition.h"

#include "dom/css_interpolation.h"
#include "dom/motion_path.h"
#include "util/string_utils.h"

#include <css/color.h>
#include <css/math_functions.h>
#include <css/properties.h>
#include <css/value_functions.h>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <string_view>
#include <vector>

namespace bro::dom {

using htmlayout::css::ComputedStyle;

namespace {

using Parts = std::vector<std::string>;

Parts partsOf(std::string_view s, char separator) {
    Parts out;
    for (const std::string_view p : htmlayout::css::topLevelParts(s, separator))
        if (!p.empty()) out.emplace_back(p);
    return out;
}

std::string joined(const Parts& parts, const char* between) {
    std::string out;
    for (const std::string& p : parts) {
        if (!out.empty()) out += between;
        out += p;
    }
    return out;
}

// ---------------------------------------------------------------------------
// Numbers, with or without a unit
// ---------------------------------------------------------------------------

struct Number {
    double value = 0;
    std::string unit;
};

bool parseNumber(const std::string& s, Number& out) {
    char* end = nullptr;
    out.value = std::strtod(s.c_str(), &end);
    if (end == s.c_str() || !std::isfinite(out.value)) return false;
    out.unit = end;
    return std::all_of(out.unit.begin(), out.unit.end(),
                       [](unsigned char c) { return std::isalpha(c) != 0 || c == '%'; });
}

bool isMath(const std::string& s) { return s.starts_with("calc(") && s.back() == ')'; }

// a + b - less, `less` being the identity a scale or a filter has instead of 0.
bool sumNumbers(const std::string& a, const std::string& b, double less, std::string& out) {
    Number x, y;
    const bool nx = parseNumber(a, x), ny = parseNumber(b, y);
    if (nx && ny) {
        if (less != 0) {
            // A percentage and a number are the same amount here.
            if (x.unit == "%") x = {x.value / 100.0, {}};
            if (y.unit == "%") y = {y.value / 100.0, {}};
        }
        if (x.unit == y.unit || (x.unit.empty() && x.value == 0) || (y.unit.empty() && y.value == 0)) {
            out = htmlayout::css::cssNumber(x.value + y.value - less) + (x.unit.empty() ? y.unit : x.unit);
            return true;
        }
        if (x.unit.empty() || y.unit.empty()) return false;
    }
    if ((!nx && !isMath(a)) || (!ny && !isMath(b)) || less != 0) return false;
    out = "calc(" + a + " + " + b + ")";
    htmlayout::css::foldMath(out);
    return true;
}

// ---------------------------------------------------------------------------
// Colours
// ---------------------------------------------------------------------------

bool sumColors(const std::string& a, const std::string& b, std::string& out) {
    htmlayout::css::Color x, y;
    if (!htmlayout::css::tryParseColor(a, x) || !htmlayout::css::tryParseColor(b, y)) return false;
    const double xa = x.a / 255.0, ya = y.a / 255.0;
    const double alpha = std::min(xa + ya, 1.0);
    if (alpha <= 0) {
        out = "rgba(0, 0, 0, 0)";
        return true;
    }
    const auto channel = [&](double p, double q) {
        return std::to_string(std::clamp(static_cast<int>(std::lround((p * xa + q * ya) / alpha)), 0, 255));
    };
    const std::string rgb = channel(x.r, y.r) + ", " + channel(x.g, y.g) + ", " + channel(x.b, y.b);
    out = alpha >= 1 ? "rgb(" + rgb + ")" : "rgba(" + rgb + ", " + htmlayout::css::cssNumber(alpha) + ")";
    return true;
}

// ---------------------------------------------------------------------------
// Values of one shape, component by component
// ---------------------------------------------------------------------------

bool sumComponents(const std::string& a, const std::string& b, std::string& out);

bool splitFunction(const std::string& s, std::string& name, std::string& inner) {
    const size_t open = s.find('(');
    if (open == std::string::npos || open == 0 || s.back() != ')') return false;
    name = s.substr(0, open);
    inner = s.substr(open + 1, s.size() - open - 2);
    return true;
}

bool sumOne(const std::string& a, const std::string& b, std::string& out) {
    if (sumNumbers(a, b, 0, out) || sumColors(a, b, out)) return true;
    std::string an, ai, bn, bi, inner;
    if (splitFunction(a, an, ai) && splitFunction(b, bn, bi) && an == bn && sumComponents(ai, bi, inner)) {
        out = an + "(" + inner + ")";
        return true;
    }
    if (a != b) return false;
    out = a;
    return true;
}

bool sumComponents(const std::string& a, const std::string& b, std::string& out) {
    const Parts al = partsOf(a, ','), bl = partsOf(b, ',');
    if (al.empty() || al.size() != bl.size()) return false;
    Parts list;
    for (size_t i = 0; i < al.size(); ++i) {
        const Parts aw = partsOf(al[i], ' '), bw = partsOf(bl[i], ' ');
        if (aw.empty() || aw.size() != bw.size()) return false;
        Parts words(aw.size());
        for (size_t k = 0; k < aw.size(); ++k)
            if (!sumOne(aw[k], bw[k], words[k])) return false;
        list.push_back(joined(words, " "));
    }
    out = joined(list, ", ");
    return true;
}

// Whether adding does anything to it at all: a value of keywords is replaced.
bool holdsQuantity(const std::string& v) {
    for (const std::string& item : partsOf(v, ','))
        for (const std::string& word : partsOf(item, ' ')) {
            Number n;
            std::string sum;
            if (parseNumber(word, n) || word.find('(') != std::string::npos || sumColors(word, word, sum)) return true;
        }
    return false;
}

// ---------------------------------------------------------------------------
// Function lists: transform, filter
// ---------------------------------------------------------------------------

// What a function's arguments are when it does nothing.
double identityOf(const std::string& name) {
    for (const char* n : {"scale", "scaleX", "scaleY", "scaleZ", "scale3d", "brightness", "contrast", "saturate", "opacity"})
        if (name == n) return 1;
    return 0;
}

// `scale(2)` with the arguments it leaves out.
Parts argumentsOf(const std::string& name, const std::string& inner, size_t want) {
    Parts args = partsOf(inner, ',');
    while (args.size() < want) {
        if (name == "scale" && !args.empty()) args.push_back(args[0]);
        else args.push_back(identityOf(name) == 1 ? "1" : "0");
    }
    return args;
}

bool sumFunctions(const std::string& a, const std::string& b, std::string& out) {
    std::string an, ai, bn, bi;
    if (!splitFunction(a, an, ai) || !splitFunction(b, bn, bi) || an != bn) return false;
    if (an == "matrix" || an == "matrix3d" || an == "rotate3d" || an == "perspective" || an == "url") return false;
    if (an == "drop-shadow") {
        std::string inner;
        if (!sumComponents(ai, bi, inner)) return false;
        out = an + "(" + inner + ")";
        return true;
    }
    const size_t n = std::max(partsOf(ai, ',').size(), partsOf(bi, ',').size());
    const Parts x = argumentsOf(an, ai, n), y = argumentsOf(an, bi, n);
    Parts args(n);
    for (size_t i = 0; i < n; ++i)
        if (!sumNumbers(x[i], y[i], identityOf(an), args[i])) return false;
    out = an + "(" + joined(args, ", ") + ")";
    return true;
}

// Accumulating pairs the lists' functions off; what is left of the longer
// follows. False where a pair is of two kinds.
bool sumFunctionLists(const std::string& a, const std::string& b, std::string& out) {
    const Parts x = partsOf(a, ' '), y = partsOf(b, ' ');
    Parts list;
    for (size_t i = 0; i < std::max(x.size(), y.size()); ++i) {
        if (i >= x.size()) list.push_back(y[i]);
        else if (i >= y.size()) list.push_back(x[i]);
        else if (std::string one; sumFunctions(x[i], y[i], one)) list.push_back(std::move(one));
        else return false;
    }
    out = joined(list, " ");
    return true;
}

// ---------------------------------------------------------------------------
// Shadows, and the individual transforms
// ---------------------------------------------------------------------------

struct Shadow {
    bool inset = false;
    std::string color = "currentcolor";
    Parts lengths;
};

Shadow parseShadow(const std::string& text, size_t lengths) {
    Shadow s;
    for (const std::string& word : partsOf(text, ' ')) {
        Number n;
        if (word == "inset") s.inset = true;
        else if (parseNumber(word, n) || isMath(word)) s.lengths.push_back(word);
        else s.color = word;
    }
    while (s.lengths.size() < lengths) s.lengths.push_back("0px");
    return s;
}

bool sumShadows(const std::string& a, const std::string& b, size_t lengths, std::string& out) {
    const Parts x = partsOf(a, ','), y = partsOf(b, ',');
    Parts list;
    for (size_t i = 0; i < std::max(x.size(), y.size()); ++i) {
        if (i >= x.size() || i >= y.size()) {
            list.push_back(i >= x.size() ? y[i] : x[i]);
            continue;
        }
        const Shadow p = parseShadow(x[i], lengths), q = parseShadow(y[i], lengths);
        if (p.inset != q.inset || p.lengths.size() != q.lengths.size()) return false;
        Parts words(1);
        if (!sumColors(p.color, q.color, words[0])) words[0] = q.color;
        for (size_t k = 0; k < p.lengths.size(); ++k) {
            std::string one;
            if (!sumNumbers(p.lengths[k], q.lengths[k], 0, one)) return false;
            words.push_back(std::move(one));
        }
        if (p.inset) words.emplace_back("inset");
        list.push_back(joined(words, " "));
    }
    out = joined(list, ", ");
    return true;
}

// translate, scale: up to three numbers, the rest the identity's.
bool sumAxes(const std::string& prop, const std::string& a, const std::string& b, bool add, std::string& out) {
    Parts x = partsOf(a, ' '), y = partsOf(b, ' ');
    if (x.empty() || y.empty()) return false;
    const bool scale = prop == "scale";
    const auto fill = [&](Parts& p, size_t n) {
        if (scale && p.size() == 1) p.push_back(p[0]);
        while (p.size() < n) p.push_back(scale ? "1" : "0px");
    };
    const size_t n = std::max<size_t>(std::max(x.size(), y.size()), scale ? 2 : 1);
    fill(x, n);
    fill(y, n);
    Parts sum(n);
    for (size_t i = 0; i < n; ++i) {
        if (scale && add) {
            // One scale after another.
            Number p, q;
            if (!parseNumber(x[i], p) || !parseNumber(y[i], q)) return false;
            sum[i] = htmlayout::css::cssNumber((p.unit == "%" ? p.value / 100 : p.value) *
                                               (q.unit == "%" ? q.value / 100 : q.value));
        } else if (!sumNumbers(x[i], y[i], scale ? 1 : 0, sum[i])) {
            return false;
        }
    }
    if (scale && n == 2 && sum[0] == sum[1]) sum.pop_back();
    out = joined(sum, " ");
    return true;
}

double degreesOf(const Number& n) {
    if (n.unit == "rad") return n.value * 180.0 / 3.14159265358979323846;
    if (n.unit == "turn") return n.value * 360.0;
    if (n.unit == "grad") return n.value * 0.9;
    return n.value;
}

struct Rotation {
    double axis[3] = {0, 0, 1};
    double degrees = 0;
};

bool parseRotation(const std::string& v, Rotation& r) {
    std::vector<double> numbers;
    bool angle = false;
    for (const std::string& word : partsOf(v, ' ')) {
        Number n;
        if (word == "x" || word == "y" || word == "z") {
            for (int i = 0; i < 3; ++i) r.axis[i] = word[0] == 'x' + i ? 1 : 0;
        } else if (!parseNumber(word, n)) {
            return false;
        } else if (n.unit.empty()) {
            numbers.push_back(n.value);
        } else {
            r.degrees = degreesOf(n);
            angle = true;
        }
    }
    if (numbers.size() == 3) {
        const double len = std::sqrt(numbers[0] * numbers[0] + numbers[1] * numbers[1] + numbers[2] * numbers[2]);
        if (len <= 0) return false;
        for (int i = 0; i < 3; ++i) r.axis[i] = numbers[static_cast<size_t>(i)] / len;
    } else if (!numbers.empty()) {
        return false;
    }
    return angle;
}

std::string rotationText(const Rotation& r) {
    const auto num = [](double v) { return htmlayout::css::cssNumber(v); };
    const std::string angle = num(r.degrees) + "deg";
    const auto is = [&](double x, double y, double z) {
        return std::fabs(r.axis[0] - x) < 1e-6 && std::fabs(r.axis[1] - y) < 1e-6 && std::fabs(r.axis[2] - z) < 1e-6;
    };
    if (is(0, 0, 1)) return angle;
    if (is(1, 0, 0)) return "x " + angle;
    if (is(0, 1, 0)) return "y " + angle;
    return num(r.axis[0]) + " " + num(r.axis[1]) + " " + num(r.axis[2]) + " " + angle;
}

// One rotation after another: about one axis the angles add, else the
// quaternions multiply.
bool sumRotations(const std::string& a, const std::string& b, std::string& out) {
    Rotation x, y;
    if (!parseRotation(a, x) || !parseRotation(b, y)) return false;
    const double dot = x.axis[0] * y.axis[0] + x.axis[1] * y.axis[1] + x.axis[2] * y.axis[2];
    if (dot > 1 - 1e-6) {
        y.degrees += x.degrees;
        out = rotationText(y);
        return true;
    }
    constexpr double kHalf = 3.14159265358979323846 / 360.0;
    const double sa = std::sin(x.degrees * kHalf), ca = std::cos(x.degrees * kHalf);
    const double sb = std::sin(y.degrees * kHalf), cb = std::cos(y.degrees * kHalf);
    const double p[3] = {x.axis[0] * sa, x.axis[1] * sa, x.axis[2] * sa};
    const double q[3] = {y.axis[0] * sb, y.axis[1] * sb, y.axis[2] * sb};
    const double w = ca * cb - (p[0] * q[0] + p[1] * q[1] + p[2] * q[2]);
    const double v[3] = {ca * q[0] + cb * p[0] + p[1] * q[2] - p[2] * q[1],
                         ca * q[1] + cb * p[1] + p[2] * q[0] - p[0] * q[2],
                         ca * q[2] + cb * p[2] + p[0] * q[1] - p[1] * q[0]};
    const double s = std::sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
    Rotation r;
    if (s > 1e-9)
        for (int i = 0; i < 3; ++i) r.axis[i] = v[i] / s;
    r.degrees = 2 * std::atan2(s, w) * 180.0 / 3.14159265358979323846;
    out = rotationText(r);
    return true;
}

// ---------------------------------------------------------------------------
// Which properties take part
// ---------------------------------------------------------------------------

// Those whose numbers do not add: a keyframe's value replaces what is there.
bool replacesAlways(const std::string& prop) {
    for (const char* n : {"display", "visibility", "overlay", "content-visibility", "font-family", "aspect-ratio",
                          "grid-template-areas", "font-feature-settings", "transform-style", "border-image-source",
                          "background-image", "mask-image", "list-style-image", "content", "font-style",
                          "offset-path", "stroke-dasharray"})
        if (prop == n) return true;
    return prop.starts_with("animation") || prop.starts_with("transition");
}

bool isWordChar(char c) { return std::isalnum(static_cast<unsigned char>(c)) != 0 || c == '-' || c == '_'; }

// `currentcolor`, wherever it stands as a word outside quotes and url().
void replaceCurrentColor(std::string& v, const std::string& color) {
    constexpr std::string_view kWord = "currentcolor";
    char quote = 0;
    for (size_t i = 0; i < v.size(); ++i) {
        if (quote) {
            if (v[i] == '\\') ++i;
            else if (v[i] == quote) quote = 0;
            continue;
        }
        if (v[i] == '"' || v[i] == '\'') {
            quote = v[i];
            continue;
        }
        if ((v[i] != 'c' && v[i] != 'C') || i + kWord.size() > v.size() || (i > 0 && isWordChar(v[i - 1]))) continue;
        bool same = true;
        for (size_t k = 0; k < kWord.size() && same; ++k)
            same = std::tolower(static_cast<unsigned char>(v[i + k])) == kWord[k];
        const size_t end = i + kWord.size();
        if (!same || (end < v.size() && isWordChar(v[end]))) continue;
        v.replace(i, kWord.size(), color);
        i += color.size() - 1;
    }
}

const std::string* valueIn(const ComputedStyle& style, const std::string& prop) {
    if (const auto it = style.find(prop); it != style.end() && !it->second.empty()) return &it->second;
    return ComputedStyle::isCustom(prop) ? style.customProperty(prop) : nullptr;
}

// Where the unit of the next `2em` in `v` is, from `from` on.
size_t emAt(const std::string& v, size_t from) {
    for (size_t i = v.find("em", from); i != std::string::npos; i = v.find("em", i + 2)) {
        if (i == 0 || (!std::isdigit(static_cast<unsigned char>(v[i - 1])) && v[i - 1] != '.')) continue;
        if (i + 2 < v.size() && isWordChar(v[i + 2])) continue;
        return i;
    }
    return std::string::npos;
}

// Lengths in em as the px they compute to, `size` being the font size.
void resolveEms(std::string& v, double size) {
    if (v.find('"') != std::string::npos || v.find("url(") != std::string::npos) return;
    for (size_t at = emAt(v, 0); at != std::string::npos; at = emAt(v, at)) {
        size_t start = at;
        while (start > 0 && (std::isdigit(static_cast<unsigned char>(v[start - 1])) || v[start - 1] == '.')) --start;
        // (An identifier that ends so, or an exponent: left alone.)
        if (start > 0 && (std::isalpha(static_cast<unsigned char>(v[start - 1])) || v[start - 1] == '_')) {
            at += 2;
            continue;
        }
        const std::string px = htmlayout::css::cssNumber(std::strtod(v.c_str() + start, nullptr) * size) + "px";
        v.replace(start, at + 2 - start, px);
        at = start + px.size();
    }
}

bool isCssWide(const std::string& v) {
    return v == "initial" || v == "inherit" || v == "unset" || v == "revert" || v == "revert-layer";
}

// margin-inline-start as margin-left, or margin-right in a right-to-left
// element. (The block sides are physical once expanded.)
std::string physicalName(const std::string& prop, bool rtl) {
    const size_t at = prop.find("inline-");
    if (at == std::string::npos) return prop;
    if (prop == "inline-size") return "width";
    const std::string head = prop.substr(0, at), tail = prop.substr(at + 7);
    if (tail == "size") return head + "width";  // min-, max-
    const bool start = tail.starts_with("start"), end = tail.starts_with("end");
    if (!start && !end) return prop;
    if (head != "margin-" && head != "padding-" && head != "border-" && head != "inset-") return prop;
    return (head == "inset-" ? std::string() : head) + (start != rtl ? "left" : "right") + tail.substr(start ? 5 : 3);
}

void putDeclaration(Declarations& props, std::string name, std::string value) {
    const auto it = std::find_if(props.begin(), props.end(), [&](const auto& had) { return had.first == name; });
    if (it != props.end()) it->second = std::move(value);
    else props.emplace_back(std::move(name), std::move(value));
}

bool neverNegative(const std::string& prop) {
    for (const char* n : {"width", "height", "font-size", "line-height", "column-width", "column-gap", "row-gap",
                          "column-rule-width", "outline-width", "flex-grow", "flex-shrink", "flex-basis", "perspective",
                          "tab-size", "stroke-width", "stroke-miterlimit", "background-size", "border-spacing",
                          "border-image-width", "border-image-outset", "border-image-slice", "mask-size", "orphans",
                          "widows", "column-count", "font-size-adjust", "font-stretch", "aspect-ratio"})
        if (prop == n) return true;
    return prop.starts_with("min-") || prop.starts_with("max-") || prop.starts_with("padding-") ||
           prop.starts_with("scroll-padding-") ||
           (prop.starts_with("border-") && (prop.ends_with("-width") || prop.ends_with("-radius")));
}

}  // namespace

void setKeyframeDeclarations(WebAnimKeyframe& kf, const Declarations& given, bool ruleOrder) {
    struct Part {
        size_t width = 1;  // 1: a longhand, given as such
        std::vector<htmlayout::css::ExpandedDecl> longhands;
    };
    std::vector<Part> parts;
    for (const auto& [name, value] : given) {
        Part p;
        const bool wide = htmlayout::css::isShorthandProperty(name);
        if (wide && !htmlayout::css::hasValueFunctions(value)) {
            p.longhands = htmlayout::css::expandShorthand(name, value);
            p.width = p.longhands.size() + 1;
        } else {
            // (What a var() comes to is known only on the element.)
            p.longhands.push_back(htmlayout::css::ExpandedDecl{name, value});
            if (wide) kf.bound = true;
        }
        parts.push_back(std::move(p));
    }
    if (!ruleOrder)
        std::stable_sort(parts.begin(), parts.end(), [](const Part& a, const Part& b) { return a.width > b.width; });
    for (Part& p : parts) {
        for (auto& d : p.longhands) {
            if (d.property.find("inline-") != std::string::npos && !ComputedStyle::isCustom(d.property)) kf.bound = true;
            putDeclaration(kf.props, std::move(d.property), std::move(d.value));
        }
    }
}

std::vector<WebAnimKeyframe> bindKeyframes(const std::vector<WebAnimKeyframe>& frames, const ComputedStyle& style,
                                           const ComputedStyle* parent) {
    const auto direction = style.find("direction");
    const bool rtl = direction != style.end() && direction->second == "rtl";
    std::vector<WebAnimKeyframe> out = frames;
    for (WebAnimKeyframe& kf : out) {
        if (!kf.bound) continue;
        Declarations props;
        for (const auto& [name, value] : kf.props) {
            if (!htmlayout::css::isShorthandProperty(name)) {
                putDeclaration(props, ComputedStyle::isCustom(name) ? name : physicalName(name, rtl), value);
                continue;
            }
            for (auto& d : htmlayout::css::expandShorthand(name, resolveKeyframeValue(name, value, style, parent)))
                putDeclaration(props, physicalName(d.property, rtl), std::move(d.value));
        }
        kf.props = std::move(props);
    }
    return out;
}

std::vector<WebAnimKeyframe> computedKeyframes(const WebAnimation& animation, const ComputedStyle& style,
                                               const ComputedStyle* parent) {
    std::vector<WebAnimKeyframe> frames = bindKeyframes(animation.keyframes, style, parent);
    const auto computed = [&](const std::string& prop, const std::string& value) {
        std::string v = resolveKeyframeValue(prop, value, style, parent);
        htmlayout::css::Color c;
        if (!ComputedStyle::isCustom(prop) && prop.find("color") != std::string::npos && htmlayout::css::tryParseColor(v, c))
            return util::serializeCssColor(c.r, c.g, c.b, c.a);
        return v;
    };
    std::vector<std::string> all;
    for (WebAnimKeyframe& kf : frames)
        for (auto& [prop, value] : kf.props) {
            value = computed(prop, value);
            if (std::find(all.begin(), all.end(), prop) == all.end()) all.push_back(prop);
        }
    for (const double at : {0.0, 1.0}) {
        Declarations missing;
        for (const std::string& prop : all) {
            const bool there = std::any_of(frames.begin(), frames.end(), [&](const WebAnimKeyframe& kf) {
                return kf.placed && kf.offset == at &&
                       std::any_of(kf.props.begin(), kf.props.end(), [&](const auto& p) { return p.first == prop; });
            });
            if (!there) missing.emplace_back(prop, computed(prop, "revert"));
        }
        if (missing.empty()) continue;
        const auto host = std::find_if(frames.begin(), frames.end(), [&](const WebAnimKeyframe& kf) {
            return kf.placed && kf.rangeName.empty() && kf.offset == at && kf.composite == WebAnimComposite::Auto &&
                   kf.easing == animation.implicitKeyframeEasing;
        });
        if (host != frames.end()) {
            host->props.insert(host->props.end(), missing.begin(), missing.end());
            continue;
        }
        WebAnimKeyframe kf;
        kf.offset = at;
        kf.easing = animation.implicitKeyframeEasing;
        kf.hasEasing = true;
        kf.composite = WebAnimComposite::Replace;
        kf.props = std::move(missing);
        const auto after = std::find_if(frames.begin(), frames.end(), [&](const WebAnimKeyframe& f) { return f.offset > at; });
        frames.insert(after, std::move(kf));
    }
    return frames;
}

bool standsForAnother(const std::string& value) {
    if (isCssWide(value) || emAt(value, 0) != std::string::npos || htmlayout::css::hasValueFunctions(value)) return true;
    for (const char* spelt : {"currentcolor", "currentColor", "CurrentColor", "CURRENTCOLOR"})
        if (value.find(spelt) != std::string::npos) return true;
    return false;
}

void clampToProperty(const std::string& prop, std::string& value) {
    if (value.find('-') == std::string::npos || !neverNegative(prop)) return;
    Parts list;
    for (const std::string& item : partsOf(value, ',')) {
        Parts words = partsOf(item, ' ');
        for (std::string& w : words) {
            Number n;
            if (parseNumber(w, n) && n.value < 0) w = "0" + n.unit;
        }
        list.push_back(joined(words, " "));
    }
    value = joined(list, ", ");
}

std::string resolveKeyframeValue(const std::string& prop, const std::string& given, const ComputedStyle& style,
                                 const ComputedStyle* parent) {
    std::string value = given;
    if (htmlayout::css::hasValueFunctions(value)) {
        bool invalid = false;
        value = htmlayout::css::resolveValueFunctions(value, {style, parent, nullptr, nullptr, prop}, invalid);
        if (invalid) value = "unset";
    }
    const bool custom = ComputedStyle::isCustom(prop);
    if (value == "revert" || value == "revert-layer") {
        // The style under the animation is what the author's rules give.
        const std::string* now = valueIn(style, prop);
        value = now ? *now : "initial";
    }
    if (value == "unset") value = custom || htmlayout::css::isInherited(prop) ? "inherit" : "initial";
    if (value == "inherit") {
        const std::string* from = parent ? valueIn(*parent, prop) : nullptr;
        value = from ? *from : "initial";
    }
    if (value == "initial" && !custom) {
        std::string initial = htmlayout::css::initialValue(prop);
        if (!initial.empty()) value = std::move(initial);
    }
    if (!custom && emAt(value, 0) != std::string::npos) {
        // (In font-size itself an em is the parent's.)
        const ComputedStyle* of = prop == "font-size" ? parent : &style;
        const std::string* size = of ? valueIn(*of, "font-size") : nullptr;
        Number n;
        if (!size) resolveEms(value, 16.0);
        else if (parseNumber(*size, n) && n.unit == "px") resolveEms(value, n.value);
    }
    if (prop == "color") {
        // (There, currentcolor is the parent's.)
        if (parent)
            if (const std::string* from = valueIn(*parent, prop)) replaceCurrentColor(value, *from);
    } else if (!custom) {
        if (const std::string* color = valueIn(style, "color")) replaceCurrentColor(value, *color);
    }
    return value;
}

std::string composeValue(const std::string& prop, const std::string& underlying, const std::string& value,
                         WebAnimComposite how) {
    if (how != WebAnimComposite::Add && how != WebAnimComposite::Accumulate) return value;
    if (underlying.empty() || value.empty() || replacesAlways(prop)) return value;
    const bool add = how == WebAnimComposite::Add;
    std::string out;
    if (isGridTrackList(prop)) return addGridTracks(underlying, value, out) ? out : value;
    // Ratios do not add: the sum is the first of the two (Values 4 §4.6.1).
    if (prop == "aspect-ratio") return underlying;

    const bool functions = prop == "transform" || prop == "filter" || prop == "backdrop-filter";
    const bool axes = prop == "translate" || prop == "rotate" || prop == "scale";
    const bool shadows = prop == "box-shadow" || prop == "text-shadow";
    if (functions || axes || shadows) {
        // Nothing with something is that something.
        if (underlying == "none") return value;
        if (value == "none") return underlying;
    }
    if (functions) {
        if (!add && sumFunctionLists(underlying, value, out)) return out;
        // (A filter list accumulates only onto one it matches; a transform is
        // otherwise done after the one under it.)
        return add || prop == "transform" ? underlying + " " + value : value;
    }
    if (shadows) {
        if (add) return underlying + ", " + value;
        return sumShadows(underlying, value, prop == "text-shadow" ? 3 : 4, out) ? out : value;
    }
    if (prop == "rotate") return sumRotations(underlying, value, out) ? out : value;
    if (axes) return sumAxes(prop, underlying, value, add, out) ? out : value;
    if (prop == "transform-origin" || prop == "perspective-origin") {
        std::string a[3], b[3], sum[3];
        if (!originParts(prop, underlying, a) || !originParts(prop, value, b)) return value;
        for (int i = 0; i < 3; ++i)
            if (!sumNumbers(a[i], b[i], 0, sum[i])) return value;
        return originText(sum);
    }
    if (!holdsQuantity(value) || !sumComponents(underlying, value, out)) return value;
    return out;
}

std::string accumulateIterations(const std::string& prop, const std::string& last, const std::string& value,
                                 double times) {
    if (!(times >= 1) || last.empty()) return value;
    // (Past this many the value is out of any range a property has.)
    const int n = static_cast<int>(std::min(times, 1000.0));
    std::string total = last;
    for (int i = 1; i < n; ++i) total = composeValue(prop, total, last, WebAnimComposite::Accumulate);
    return composeValue(prop, total, value, WebAnimComposite::Accumulate);
}

}  // namespace bro::dom
