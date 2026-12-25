// `__bro_web_animations`: what script hands the Web Animations API, read into
// the engine's records. js/web_animations.js does the reading a page can see
// (which members, in which order, converted how); this file has the CSS half:
// which properties there are, their values, easings, offsets and places on a
// timeline.

#include "bronze_host/host_web_animations_internal.h"

#include "bronze_host/host_builder.h"
#include "bronze_host/host_js_modules.h"
#include "bronze_host/host_runtime.h"
#include "bronze_host/host_values.h"
#include "dom/css_easing.h"
#include "dom/value_composition.h"
#include "dom/web_animations.h"

#include <css/check.h>
#include <css/math_functions.h>
#include <css/properties.h>

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <iterator>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

extern "C" void bro_web_animations_main();

namespace bro::bronze_host {

namespace {

// Properties no keyframe sets (Web Animations §6.6.2, CSS Animations 1 §3 and
// the "Animation type: not animatable" ones).
bool neverAnimated(std::string_view p) {
    if (p.starts_with("animation") || p.starts_with("transition")) return true;
    for (std::string_view n : {"contain", "direction", "text-combine-upright", "text-orientation", "unicode-bidi",
                               "will-change", "writing-mode"})
        if (p == n) return true;
    return false;
}

// The property script calls `name`: "" when there is none it can animate.
std::string cssNameOf(const std::string& name) {
    if (name.starts_with("--")) return name.size() > 2 ? name : std::string();
    if (name.find('-') != std::string::npos || name == "float") return {};
    if (name == "cssFloat") return "float";
    if (name == "cssOffset") return "offset";
    std::string css;
    css.reserve(name.size() + 4);
    if (name.starts_with("webkit")) css.push_back('-');
    for (char c : name) {
        if (c >= 'A' && c <= 'Z') {
            css.push_back('-');
            css.push_back(static_cast<char>(c - 'A' + 'a'));
        } else {
            css.push_back(c);
        }
    }
    if (neverAnimated(css)) return {};
    const bool known = htmlayout::css::isReadProperty(css) || htmlayout::css::isShorthandProperty(css);
    return known ? css : std::string();
}

// A function the module put on the hooks, called; its exceptions go on to the
// page.
Value callHook(const char* name, Value first, const char* second = nullptr) {
    const ev::Persistent arg(first);  // finding the function allocates
    const ev::Persistent hooks(ev::globalValue("__bro_web_animations").value);
    const ev::Persistent fn(ev::getProperty(hooks.get(), name));
    if (!ev::isFunction(fn.get())) ev::throwTypeError("Web Animations are not installed");
    const ev::Persistent text(second ? ev::fromUtf8(second) : ev::undefined());
    const Value args[2] = {arg.get(), text.get()};
    ev::CallResult r = ev::call(fn.get(), ev::undefined(), std::span<const Value>(args, 2));
    if (r.thrown) ev::throwValue(r.value);
    return r.value;
}

uint32_t lengthOf(const ev::Persistent& arr) {
    const Value len = ev::getProperty(arr.get(), "length");
    uint32_t n = 0;
    if (!ev::isNumber(len) || !lengthWithin(ev::toDouble(len), kMaxHostListLength, n)) return 0;
    return n;
}

// `rgb(1,2,3)` as CSS writes it back: `rgb(1, 2, 3)`. Text in quotes and
// url()s stays.
std::string tidied(const std::string& in) {
    std::string out;
    out.reserve(in.size() + 8);
    char quote = 0;
    bool url = false;
    for (size_t i = 0; i < in.size(); ++i) {
        const char c = in[i];
        out.push_back(c);
        if (quote) {
            if (c == '\\' && i + 1 < in.size()) out.push_back(in[++i]);
            else if (c == quote) quote = 0;
            continue;
        }
        if (url) {
            url = c != ')';
            continue;
        }
        if (c == '"' || c == '\'') quote = c;
        else if (c == '(' && i >= 3 && in.compare(i - 3, 3, "url") == 0) url = true;
        else if (c == ',' && i + 1 < in.size() && in[i + 1] != ' ') out.push_back(' ');
    }
    return out;
}

dom::TimingFunction easingOf(const std::string& text) {
    dom::TimingFunction f;
    if (!dom::tryParseEasing(text, f)) ev::throwTypeError(("'" + text + "' is not an easing function").c_str());
    return f;
}

dom::WebAnimComposite compositeOf(const std::string& text) {
    if (text == "replace") return dom::WebAnimComposite::Replace;
    if (text == "add") return dom::WebAnimComposite::Add;
    if (text == "accumulate") return dom::WebAnimComposite::Accumulate;
    return dom::WebAnimComposite::Auto;
}

// An offset's number, NaN where script gave none; a place on a named range
// goes into `kf`.
double offsetOf(Value v, dom::WebAnimKeyframe& kf) {
    if (ev::isNumber(v)) return ev::toDouble(v);
    if (!ev::isString(v) && !ev::isObject(v)) return std::nan("");
    if (ev::isString(v)) {
        std::string text = ev::toUtf8(v);
        htmlayout::css::foldMath(text);
        char* end = nullptr;
        const double n = std::strtod(text.c_str(), &end);
        if (end != text.c_str() && *end == '\0' && std::isfinite(n)) return n;
    }
    double n = std::nan("");
    if (!parseKeyframeRange(v, kf, n)) ev::throwTypeError("Not a keyframe offset");
    return n;
}

// The declarations of one keyframe: `declared` as script reads them back,
// `props` the longhands they come to.
void setProperties(dom::WebAnimKeyframe& kf, dom::Declarations given) {
    dom::setKeyframeDeclarations(kf, given, /*ruleOrder=*/false);
    if (std::any_of(given.begin(), given.end(), [](const auto& d) { return htmlayout::css::isShorthandProperty(d.first); }))
        kf.declared = std::move(given);
}

// Offsets in order and in [0, 1], and those not given spread evenly between
// their neighbours (§6.6.5).
void placeKeyframes(std::vector<dom::WebAnimKeyframe>& frames) {
    double last = 0;
    for (const auto& kf : frames) {
        const double o = kf.specifiedOffset;
        if (std::isnan(o)) continue;
        if (!(o >= last && o <= 1)) ev::throwTypeError("Keyframe offsets must be in order, from 0 to 1");
        last = o;
    }
    const size_t n = frames.size();
    if (!n) return;
    std::vector<double> at(n);
    for (size_t i = 0; i < n; ++i) at[i] = frames[i].specifiedOffset;
    if (std::isnan(at[n - 1])) at[n - 1] = 1;
    if (std::isnan(at[0])) at[0] = 0;
    for (size_t i = 1; i < n; ++i) {
        if (!std::isnan(at[i])) continue;
        size_t j = i;
        while (std::isnan(at[j])) ++j;
        const double from = at[i - 1], step = (at[j] - from) / static_cast<double>(j - i + 1);
        for (size_t k = i; k < j; ++k) at[k] = from + step * static_cast<double>(k - i + 1);
        i = j;
    }
    for (size_t i = 0; i < n; ++i) frames[i].offset = at[i];
}

}  // namespace

void installWebAnimationHooks() {
    ObjectBuilder b;
    b.def("cssName", 1, [](Value, std::span<const Value> a) {
        const Value v = argAt(a, 0);
        const std::string css = ev::isString(v) ? cssNameOf(ev::toUtf8(v)) : std::string();
        return css.empty() ? ev::undefined() : ev::fromUtf8(css);
    });
    ev::registerGlobal("__bro_web_animations", b.get());
    bronze::embed::runEntry(bro_web_animations_main);
}

std::vector<dom::WebAnimKeyframe> readKeyframes(Value source) {
    const ev::Persistent list(callHook("keyframes", source));
    const uint32_t count = lengthOf(list);
    std::vector<dom::WebAnimKeyframe> frames, named;
    std::vector<std::string> easings;
    for (uint32_t i = 1; i < count; ++i) {
        const ev::Persistent item(ev::getElement(list.get(), i));
        const uint32_t n = lengthOf(item);
        dom::WebAnimKeyframe kf;
        kf.specifiedOffset = offsetOf(ev::getElement(item.get(), 0), kf);
        const std::string easing = ev::toUtf8(ev::getElement(item.get(), 1));
        kf.easing = easingOf(easing);
        kf.hasEasing = true;
        kf.composite = compositeOf(ev::toUtf8(ev::getElement(item.get(), 2)));
        std::vector<std::pair<std::string, std::string>> given;
        for (uint32_t k = 3; k + 1 < n; k += 2) {
            std::string name = ev::toUtf8(ev::getElement(item.get(), k));
            std::string value = ev::toUtf8(ev::getElement(item.get(), k + 1));
            // A value the property does not take is as if it were not there.
            if (!name.starts_with("--")) {
                if (value.empty() || htmlayout::css::checkDeclaration(name, value) != htmlayout::css::DeclarationProblem::None)
                    continue;
                value = tidied(value);
            }
            given.emplace_back(std::move(name), std::move(value));
        }
        setProperties(kf, std::move(given));
        if (kf.rangeName.empty()) {
            frames.push_back(std::move(kf));
        } else {
            named.push_back(std::move(kf));
        }
    }
    // Easings beyond the keyframes there are must be easings all the same.
    const ev::Persistent unused(ev::getElement(list.get(), 0));
    for (uint32_t i = 0, n = lengthOf(unused); i < n; ++i) easingOf(ev::toUtf8(ev::getElement(unused.get(), i)));
    placeKeyframes(frames);
    frames.insert(frames.end(), std::make_move_iterator(named.begin()), std::make_move_iterator(named.end()));
    return frames;
}

dom::PseudoId readPseudoElement(Value v) {
    if (ev::isNull(v) || ev::isUndefined(v)) return dom::PseudoId::None;
    const std::string text = ev::toUtf8(v);
    dom::PseudoId id = dom::PseudoId::None;
    if (!dom::parsePseudo(text, id))
        ev::throwValue(hostMakeDomError("SyntaxError", ("'" + text + "' is not a pseudo-element").c_str()));
    return id;
}

void readEffectTiming(Value options, const char* kind, dom::WebAnimEffect& e, EffectOptions& out) {
    const ev::Persistent given(callHook("timing", options, kind));
    const auto member = [&](const char* name) { return ev::getProperty(given.get(), name); };
    const auto number = [&](const char* name, double& field, uint32_t bit) {
        const Value v = member(name);
        if (!ev::isNumber(v)) return;
        field = ev::toDouble(v);
        out.mask |= bit;
    };
    const auto text = [&](const char* name) {
        const Value v = member(name);
        return ev::isString(v) ? ev::toUtf8(v) : std::string();
    };

    // The easing first: the one that can still be refused.
    if (const Value v = member("easing"); ev::isString(v)) {
        e.easing = easingOf(ev::toUtf8(v));
        out.mask |= dom::kTimingEasing;
    }
    if (const Value v = member("pseudoElement"); ev::isString(v)) e.pseudo = readPseudoElement(v);

    number("delay", e.delay, dom::kTimingDelay);
    number("endDelay", e.endDelay, dom::kTimingEndDelay);
    number("iterations", e.iterations, dom::kTimingIterations);
    number("iterationStart", e.iterationStart, 0);
    if (const Value v = member("duration"); !ev::isUndefined(v)) {
        e.durationAuto = !ev::isNumber(v);
        e.duration = e.durationAuto ? 0.0 : ev::toDouble(v);
        out.mask |= dom::kTimingDuration;
    }
    if (const std::string d = text("direction"); !d.empty()) {
        e.direction = d == "reverse"             ? dom::WebAnimDirection::Reverse
                      : d == "alternate"         ? dom::WebAnimDirection::Alternate
                      : d == "alternate-reverse" ? dom::WebAnimDirection::AlternateReverse
                                                 : dom::WebAnimDirection::Normal;
        out.mask |= dom::kTimingDirection;
    }
    if (const std::string f = text("fill"); !f.empty()) {
        e.fillAuto = f == "auto";
        e.fill = f == "forwards"    ? dom::WebAnimFill::Forwards
                 : f == "backwards" ? dom::WebAnimFill::Backwards
                 : f == "both"      ? dom::WebAnimFill::Both
                                    : dom::WebAnimFill::None;
        out.mask |= dom::kTimingFill;
    }
    if (const std::string c = text("composite"); !c.empty()) e.composite = compositeOf(c);
    if (const std::string c = text("iterationComposite"); !c.empty()) e.accumulateIterations = c == "accumulate";
    out.id = text("id");
}

}  // namespace bro::bronze_host
