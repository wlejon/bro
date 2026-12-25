// What SVG animations make of a value: the values of each as read, the one a
// progress falls on, and the sandwich of them over the base value (SMIL's
// animation sandwich: later begins on top, additive ones added to what is
// under them).

#include "dom/svg_animation_impl.h"

#include "dom/document.h"
#include "dom/element.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <numbers>
#include <optional>

namespace bro::dom {

namespace {

std::string lowered(std::string_view s) {
    std::string out(s);
    for (char& c : out)
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c + 32);
    return out;
}

const std::string& attr(const Element* el, const char* name) {
    const std::string& v = el->getAttribute(name);
    return v.empty() ? el->getAttribute(lowered(name)) : v;
}

double numberOf(const Element* el, const char* name) {
    const std::vector<double> v = smilNumbers(attr(el, name));
    return v.empty() ? 0.0 : v[0];
}

// An attribute's value where the element gives none, for what is added to it.
std::string_view initialOf(std::string_view name) {
    for (std::string_view one : {"slope", "exponent", "amplitude", "numoctaves", "surfacescale", "diffuseconstant",
                                 "specularconstant", "specularexponent", "opacity", "fill-opacity", "stroke-opacity",
                                 "stop-opacity", "flood-opacity", "stroke-width"})
        if (name == one) return "1";
    if (name == "markerwidth" || name == "markerheight") return "3";
    if (name == "stroke-miterlimit") return "4";
    if (name == "fill" || name == "color" || name == "stop-color" || name == "flood-color") return "black";
    if (name == "lighting-color") return "white";
    return {};
}

// A transform's arguments with the ones left out: rotate(a cx cy),
// translate(x y), scale(x y), skewX(a).
// Empty for what is not a list of as many as the type takes.
std::vector<double> transformArguments(const std::string& type, std::string_view text) {
    std::vector<double> v;
    const size_t most = type == "rotate" ? 3 : type == "translate" || type == "scale" ? 2 : 1;
    if (!smilOnlyNumbers(text, v) || v.size() > most) return {};
    if (type == "rotate") v.resize(3, 0.0);
    else if (type == "translate") v.resize(2, 0.0);
    else if (type == "scale") { if (v.empty()) v.push_back(1); if (v.size() < 2) v.push_back(v[0]); v.resize(2); }
    else v.resize(1, 0.0);
    return v;
}

std::vector<double> transformIdentity(const std::string& type) {
    if (type == "scale") return {1, 1};
    return std::vector<double>(type == "rotate" ? 3 : type == "translate" ? 2 : 1, 0.0);
}

// The outline an <mpath> names, drawn from where its element's path starts.
std::optional<gfx::Path> outlineOf(const Element* el, std::string& key) {
    const std::string tag = lowered(el->tagName());
    const auto f = [&](const char* name) { return static_cast<float>(numberOf(el, name)); };
    gfx::Path p;
    if (tag == "path") {
        key = attr(el, "d");
        return gfx::parseSvgPath(key);
    }
    for (const char* name : {"x", "y", "width", "height", "cx", "cy", "r", "rx", "ry", "x1", "y1", "x2", "y2", "points"})
        key += attr(el, name) + '|';
    if (tag == "rect") p.addRect(gfx::Rect::xywh(f("x"), f("y"), f("width"), f("height")));
    else if (tag == "circle") p.addOval({f("cx") - f("r"), f("cy") - f("r"), f("cx") + f("r"), f("cy") + f("r")});
    else if (tag == "ellipse") p.addOval({f("cx") - f("rx"), f("cy") - f("ry"), f("cx") + f("rx"), f("cy") + f("ry")});
    else if (tag == "line") p.moveTo(f("x1"), f("y1")).lineTo(f("x2"), f("y2"));
    else if (tag == "polyline" || tag == "polygon") {
        const std::vector<double> n = smilNumbers(attr(el, "points"));
        for (size_t i = 0; i + 1 < n.size(); i += 2) {
            const gfx::Point at{static_cast<float>(n[i]), static_cast<float>(n[i + 1])};
            if (i == 0) p.moveTo(at);
            else p.lineTo(at);
        }
        if (tag == "polygon" && !p.empty()) p.close();
    } else {
        return std::nullopt;
    }
    return p;
}

// Each vertex's share of the length: where linear motion is at even times.
std::vector<double> vertexFractions(const gfx::Path& p) {
    std::vector<double> at{0};
    double sum = 0;
    gfx::Point pen, start;
    size_t k = 0;
    const auto pts = p.points();
    for (const gfx::Path::Verb v : p.verbs()) {
        gfx::Path piece;
        piece.moveTo(pen);
        switch (v) {
            case gfx::Path::Verb::Move:
                pen = start = pts[k++];
                continue;
            case gfx::Path::Verb::Line: pen = pts[k++]; piece.lineTo(pen); break;
            case gfx::Path::Verb::Quad: piece.quadTo(pts[k], pts[k + 1]); pen = pts[k + 1]; k += 2; break;
            case gfx::Path::Verb::Cubic: piece.cubicTo(pts[k], pts[k + 1], pts[k + 2]); pen = pts[k + 2]; k += 3; break;
            case gfx::Path::Verb::Close: piece.lineTo(start); pen = start; break;
        }
        sum += gfx::PathMeasure(piece).length();
        at.push_back(sum);
    }
    if (sum > 0)
        for (double& v : at) v /= sum;
    return at;
}

} // namespace

SmilPlace locateSmil(size_t n, const std::vector<double>& times, const std::vector<TimingFunction>& splines,
                     bool discrete, double p) {
    if (n < 2) return {};
    const bool timed = times.size() == n;
    if (discrete) {
        size_t i = 0;
        if (timed) while (i + 1 < n && times[i + 1] <= p) ++i;
        else i = std::min(n - 1, static_cast<size_t>(std::max(0.0, p) * static_cast<double>(n) + 1e-9));
        return {i, 0};
    }
    SmilPlace at;
    if (timed) {
        while (at.index + 2 < n && times[at.index + 1] <= p) ++at.index;
        const double from = times[at.index], span = times[at.index + 1] - from;
        at.t = span > 0 ? std::clamp((p - from) / span, 0.0, 1.0) : 1.0;
    } else {
        const double x = std::max(0.0, p) * static_cast<double>(n - 1);
        at.index = std::min(n - 2, static_cast<size_t>(x));
        at.t = std::min(1.0, x - static_cast<double>(at.index));
    }
    if (splines.size() == n - 1) at.t = splines[at.index].apply(static_cast<float>(at.t));
    return at;
}

// ---------------------------------------------------------------------------
// Reading an animation element
// ---------------------------------------------------------------------------

void SvgAnimations::parse(Animation& a, Element* el) {
    constexpr double kInf = std::numeric_limits<double>::infinity();
    a.version = ++versions_;
    a.readAt = Element::paintEpoch();
    a.haveValues = false;
    a.motionKey.clear();
    a.path.reset();

    a.name = lowered(smilTrim(attr(el, "attributeName")));
    if (a.tag == Tag::Transform && a.name.empty()) a.name = "transform";
    a.transformType = lowered(smilTrim(attr(el, "type")));
    if (a.transformType.empty()) a.transformType = "translate";

    std::string timing;
    for (const char* name : {"begin", "end", "dur", "min", "max", "repeatCount", "repeatDur", "restart"})
        timing += attr(el, name) + '\n';
    if (!a.timingText.empty() && a.timingText != timing) {
        // Its intervals are made again, from its new timing and the events
        // and calls it has had.
        a.hold();
        a.past.clear();
        a.hasCurrent = a.begun = false;
        a.lastIteration = 0;
    }
    a.timingText = std::move(timing);

    SmilTiming& t = a.timing;
    t.begin = parseSmilConditions(attr(el, "begin"), true);
    t.end = parseSmilConditions(attr(el, "end"), false);
    t.hasEnd = !attr(el, "end").empty();
    const auto clock = [&](const char* name, double fallback) {
        double ms = 0;
        return parseSmilClock(attr(el, name), ms) ? ms : fallback;
    };
    t.dur = clock("dur", kInf);
    if (!(t.dur > 0)) t.dur = kInf;
    t.min = clock("min", 0);
    t.max = clock("max", kInf);
    if (!(t.max > 0)) t.max = kInf;
    t.repeatCount = -1;
    if (const std::string_view count = smilTrim(attr(el, "repeatCount")); count == "indefinite") t.repeatCount = kInf;
    else if (const std::vector<double> n = smilNumbers(count); !n.empty() && n[0] > 0) t.repeatCount = n[0];
    t.repeatDur = smilTrim(attr(el, "repeatDur")) == "indefinite" ? kInf : clock("repeatDur", -1);
    if (!(t.repeatDur > 0)) t.repeatDur = -1;
    const std::string_view restart = smilTrim(attr(el, "restart"));
    t.restart = restart == "never" ? SmilTiming::Restart::Never
                : restart == "whenNotActive" ? SmilTiming::Restart::WhenNotActive
                                             : SmilTiming::Restart::Always;
    t.freeze = smilTrim(attr(el, "fill")) == "freeze";

    a.additive = smilTrim(attr(el, "additive")) == "sum";
    a.accumulate = smilTrim(attr(el, "accumulate")) == "sum";
    const std::string calc = lowered(smilTrim(attr(el, "calcMode")));
    a.calc = calc == "discrete" ? SmilCalc::Discrete
             : calc == "linear" ? SmilCalc::Linear
             : calc == "spline" ? SmilCalc::Spline
             : calc == "paced" || a.tag == Tag::Motion ? SmilCalc::Paced
                                                       : SmilCalc::Linear;

    a.keyTimes.clear();
    a.keyPoints.clear();
    a.splines.clear();
    const auto list = [&](const char* name, std::vector<double>& out) {
        for (const std::string& s : smilSplit(attr(el, name), ';'))
            if (const std::vector<double> n = smilNumbers(s); !n.empty()) out.push_back(n[0]);
    };
    list("keyTimes", a.keyTimes);
    list("keyPoints", a.keyPoints);
    for (const std::string& s : smilSplit(attr(el, "keySplines"), ';')) {
        const std::vector<double> n = smilNumbers(s);
        if (n.size() != 4 || std::any_of(n.begin(), n.end(), [](double v) { return v < 0 || v > 1; })) {
            a.splines.clear();
            break;
        }
        a.splines.push_back(TimingFunction::fromCubic({static_cast<float>(n[0]), static_cast<float>(n[1]),
                                                       static_cast<float>(n[2]), static_cast<float>(n[3])}));
    }

    a.raw.clear();
    a.rawBy.clear();
    a.toOnly = a.byOnly = false;
    const bool hasFrom = el->hasAttribute("from"), hasTo = el->hasAttribute("to"), hasBy = el->hasAttribute("by");
    if (a.tag == Tag::Set) {
        a.raw = {attr(el, "to")};
        a.additive = a.accumulate = false;
    } else if (el->hasAttribute("values")) {
        a.raw = smilSplit(attr(el, "values"), ';');
    } else if (hasFrom && (hasTo || hasBy)) {
        a.raw = {attr(el, "from"), hasTo ? attr(el, "to") : std::string()};
        if (!hasTo) a.rawBy = attr(el, "by");
    } else if (hasTo) {
        a.raw = {attr(el, "to")};
        a.toOnly = true;
        a.accumulate = false;
    } else if (hasBy) {
        a.raw = {attr(el, "by")};
        a.byOnly = true;
        a.additive = true;
    }

    // Key times that do not fit the values leave the animation without effect.
    const size_t count = !a.keyPoints.empty() ? a.keyPoints.size() : a.toOnly || a.byOnly ? 2 : a.raw.size();
    bool ok = a.tag == Tag::Motion || (!a.raw.empty() && !a.name.empty());
    if (a.calc == SmilCalc::Paced) {
        a.keyTimes.clear();
        a.keyPoints.clear();
    } else if (!a.keyTimes.empty()) {
        if (a.tag != Tag::Motion || !a.keyPoints.empty()) ok = ok && a.keyTimes.size() == count;
        ok = ok && a.keyTimes.front() == 0 && std::is_sorted(a.keyTimes.begin(), a.keyTimes.end()) &&
             a.keyTimes.back() <= 1 && (a.calc == SmilCalc::Discrete || a.keyTimes.size() < 2 || a.keyTimes.back() == 1);
    }
    if (a.calc == SmilCalc::Spline)
        ok = ok && !a.splines.empty() && (a.keyTimes.empty() || a.splines.size() + 1 == a.keyTimes.size());
    if (a.calc != SmilCalc::Spline) a.splines.clear();
    if (a.tag == Tag::Transform)
        ok = ok && (a.transformType == "translate" || a.transformType == "scale" || a.transformType == "rotate" ||
                    a.transformType == "skewx" || a.transformType == "skewy");
    a.valid = ok;
}

void SvgAnimations::readValues(Animation& a, const std::string& fontSize, const std::string& color) {
    if (a.haveValues && a.valuesFont == fontSize && a.valuesColor == color) return;
    a.haveValues = true;
    a.valuesFont = fontSize;
    a.valuesColor = color;
    a.values.clear();
    a.paced.clear();
    a.transforms.clear();
    a.steps = false;

    std::vector<double> gaps;   // between neighbours, for paced animation
    if (a.tag == Tag::Transform) {
        // (A from-by animation's second place is made of `by` below.)
        for (const std::string& s : a.raw)
            a.transforms.push_back(transformArguments(a.transformType, &s == &a.raw.back() && !a.rawBy.empty() ? a.rawBy : s));
        if (std::any_of(a.transforms.begin(), a.transforms.end(), [](const auto& v) { return v.empty(); })) {
            a.transforms.clear();
            return;   // a value it cannot read: without effect
        }
        if (a.toOnly) a.transforms.insert(a.transforms.begin(), transformIdentity(a.transformType));
        if (a.byOnly || !a.rawBy.empty()) {
            const std::vector<double> from = a.byOnly ? transformIdentity(a.transformType) : a.transforms[0];
            std::vector<double> to = smilNumbers(a.byOnly ? a.raw[0] : a.rawBy);
            to.resize(from.size(), a.transformType == "scale" && !to.empty() ? to[0] : 0.0);
            for (size_t i = 0; i < to.size(); ++i) to[i] += from[i];
            a.transforms = {from, to};
        }
        for (size_t i = 0; i + 1 < a.transforms.size(); ++i) {
            const auto &p = a.transforms[i], &q = a.transforms[i + 1];
            // (A rotation's pace is its angle's.)
            double sum = 0;
            for (size_t k = 0; k < (a.transformType == "rotate" ? 1 : p.size()); ++k) sum += (q[k] - p[k]) * (q[k] - p[k]);
            gaps.push_back(std::sqrt(sum));
        }
    } else {
        const SmilType type = smilTypeOf(a.name);
        const std::vector<double> size = smilNumbers(fontSize);
        const double em = size.empty() ? 16.0 : size[0];
        for (const std::string& s : a.raw)
            a.values.push_back(parseSmilValue(&s == &a.raw.back() && !a.rawBy.empty() ? a.rawBy : s, type, em, color));
        if (std::any_of(a.values.begin(), a.values.end(), [&](const SmilValue& v) { return !smilLegal(v, type, a.name); })) {
            a.values.clear();
            return;
        }
        if (!a.rawBy.empty()) a.values[1] = smilAdd(a.values[0], parseSmilValue(a.rawBy, type, em, color));
        if (a.byOnly) {
            SmilValue zero = a.values[0];
            for (double& v : zero.n) v = 0;
            a.values.insert(a.values.begin(), zero);
        }
        for (size_t i = 0; i + 1 < a.values.size(); ++i) {
            if (!smilCompatible(a.values[i], a.values[i + 1])) a.steps = true;
            gaps.push_back(smilDistance(a.values[i], a.values[i + 1]));
        }
    }
    double total = 0;
    for (const double g : gaps) total += std::max(0.0, g);
    if (a.calc == SmilCalc::Paced && total > 0 && !a.steps) {
        double sum = 0;
        a.paced.push_back(0);
        for (const double g : gaps) a.paced.push_back((sum += g) / total);
    }
}

// ---------------------------------------------------------------------------
// The sandwich
// ---------------------------------------------------------------------------

SmilValue SvgAnimations::effect(Animation& a, const Part& part, const SmilValue& under, SmilType) {
    if (a.values.empty()) return under;
    const bool discrete = a.calc == SmilCalc::Discrete || a.steps;
    if (a.toOnly) {
        SmilValue from = under, to = a.values[0];
        const SmilPlace at = locateSmil(2, a.keyTimes, a.splines, discrete, part.progress);
        if (!smilCompatible(from, to)) {
            if (from.numeric() || !from.text.empty() || !to.numeric()) return part.progress < 0.5 ? under : a.values[0];
            from = to;   // nothing there: from zero
            for (double& v : from.n) v = 0;
        }
        return smilBlend(from, to, discrete ? static_cast<double>(at.index) : at.t);
    }
    const SmilPlace at = locateSmil(a.values.size(), a.paced.empty() ? a.keyTimes : a.paced, a.splines, discrete,
                                    part.progress);
    SmilValue v = at.t > 0 ? smilBlend(a.values[at.index], a.values[at.index + 1], at.t) : a.values[at.index];
    if (a.accumulate && part.iteration > 0) v = smilAdd(v, a.values.back(), part.iteration);
    return a.additive ? smilAdd(under, v) : v;
}

std::string SvgAnimations::compose(const Value& v, const std::string& base, const std::string& fontSize,
                                   const std::string& color) {
    const SmilType type = smilTypeOf(v.name);
    const std::vector<double> size = smilNumbers(fontSize);
    SmilValue acc = parseSmilValue(base.empty() ? initialOf(v.name) : std::string_view(base), type,
                                   size.empty() ? 16.0 : size[0], color);
    for (const Part& part : v.parts) {
        readValues(*part.animation, fontSize, color);
        acc = effect(*part.animation, part, acc, type);
    }
    return acc.toString();
}

std::string SvgAnimations::composeTransform(const Value& v, const std::string& base) {
    std::string acc = base;
    for (const Part& part : v.parts) {
        Animation& a = *part.animation;
        readValues(a, {}, {});
        if (a.tag != Tag::Transform) {   // a <set> of the whole list
            SmilValue under;
            under.text = acc;
            acc = effect(a, part, under, SmilType::Text).toString();
            continue;
        }
        if (a.transforms.empty()) continue;
        const SmilPlace at = locateSmil(a.transforms.size(), a.paced.empty() ? a.keyTimes : a.paced, a.splines,
                                        a.calc == SmilCalc::Discrete, part.progress);
        std::vector<double> n = a.transforms[at.index];
        if (at.t > 0)
            for (size_t i = 0; i < n.size(); ++i) n[i] += (a.transforms[at.index + 1][i] - n[i]) * at.t;
        if (a.accumulate && part.iteration > 0) {
            const std::vector<double> none = transformIdentity(a.transformType);
            for (size_t i = 0; i < n.size(); ++i) n[i] += (a.transforms.back()[i] - none[i]) * part.iteration;
        }
        std::string text = a.transformType + '(';
        for (size_t i = 0; i < n.size(); ++i) text += (i ? " " : "") + smilNumber(n[i]);
        text += ')';
        acc = a.additive && !acc.empty() ? acc + ' ' + text : text;
    }
    return acc;
}

// ---------------------------------------------------------------------------
// Motion
// ---------------------------------------------------------------------------

void SvgAnimations::readMotion(Animation& a, Element* el) {
    std::string key;
    std::optional<gfx::Path> path;
    const Element* mpath = nullptr;
    for (const Element* c : el->children())
        if (lowered(c->tagName()) == "mpath") { mpath = c; break; }
    if (mpath) {
        std::string href(smilTrim(attr(mpath, "href")));
        if (href.empty()) href = std::string(smilTrim(attr(mpath, "xlink:href")));
        const Element* target = href.size() > 1 && href[0] == '#' ? elementById(href.substr(1)) : nullptr;
        if (target) path = outlineOf(target, key);
    } else if (el->hasAttribute("path")) {
        key = attr(el, "path");
        if (key == a.motionKey && a.path) return;
        path = gfx::parseSvgPath(key);
    } else {
        std::vector<gfx::Point> at;
        bool legal = true;
        const auto point = [&legal](std::string_view s) {
            std::vector<double> n;
            if (!smilOnlyNumbers(s, n) || n.size() != 2) { legal = false; return gfx::Point{}; }
            return gfx::Point{static_cast<float>(n[0]), static_cast<float>(n[1])};
        };
        if (a.toOnly || a.byOnly) at.push_back({});
        const bool fromBy = !a.rawBy.empty();
        for (size_t i = 0; i < (fromBy ? size_t{1} : a.raw.size()); ++i) { at.push_back(point(a.raw[i])); key += a.raw[i] + ';'; }
        if (fromBy) { at.push_back(at[0] + point(a.rawBy)); key += a.rawBy; }
        if (!legal) at.clear();
        gfx::Path p;
        for (size_t i = 0; i < at.size(); ++i) {
            if (i == 0) p.moveTo(at[i]);
            else p.lineTo(at[i]);
        }
        path = std::move(p);
    }
    if (key == a.motionKey && a.path) return;
    a.motionKey = key;
    a.path.reset();
    if (!path || path->empty()) return;
    a.pathStart = path->points().empty() ? gfx::Point{} : path->points()[0];
    a.vertices = vertexFractions(*path);
    a.path = std::make_unique<gfx::PathMeasure>(*path, 0.01f, true);
    const std::string rotate = lowered(smilTrim(attr(el, "rotate")));
    a.rotate = rotate == "auto" ? Animation::Rotate::Auto
               : rotate == "auto-reverse" ? Animation::Rotate::AutoReverse
                                          : Animation::Rotate::Fixed;
    std::vector<double> angle;
    a.angle = smilOnlyNumbers(rotate, angle) && angle.size() == 1 ? angle[0] : 0.0;
}

void SvgAnimations::composeMotion(Target& target) {
    gfx::Matrix acc;
    for (const Part& part : target.motionParts) {
        Animation& a = *part.animation;
        Element* el = live(a);
        if (!el) continue;
        readMotion(a, el);
        if (!a.path) continue;
        double along = part.progress;
        if (a.calc != SmilCalc::Paced) {
            const std::vector<double>& stops = a.keyPoints.empty() ? a.vertices : a.keyPoints;
            const SmilPlace at = locateSmil(stops.size(), a.keyTimes, a.splines, a.calc == SmilCalc::Discrete, part.progress);
            along = stops.empty() ? 0.0 : stops[at.index];
            if (at.t > 0) along += (stops[at.index + 1] - along) * at.t;
        }
        const float length = a.path->length();
        gfx::Point pos = a.pathStart, tangent{1, 0};
        if (length > 0) a.path->at(static_cast<float>(std::clamp(along, 0.0, 1.0)) * length, pos, tangent);
        if (a.accumulate && part.iteration > 0) {
            gfx::Point last = a.pathStart, ignored;
            if (length > 0) a.path->at(length, last, ignored);
            pos = pos + last * static_cast<float>(part.iteration);
        }
        gfx::Matrix m = gfx::Matrix::translate(pos.x, pos.y);
        double angle = a.angle * std::numbers::pi / 180.0;
        if (a.rotate != Animation::Rotate::Fixed) {
            angle = std::atan2(tangent.y, tangent.x);
            if (a.rotate == Animation::Rotate::AutoReverse) angle += std::numbers::pi;
        }
        if (angle != 0) m = m * gfx::Matrix::rotate(static_cast<float>(angle));
        acc = a.additive ? acc * m : m;
    }
    const double out[6] = {acc.a, acc.b, acc.c, acc.d, acc.e, acc.f};
    std::copy(out, out + 6, target.motion);
}

} // namespace bro::dom
