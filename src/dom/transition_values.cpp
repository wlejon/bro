#include "dom/transition_values.h"

#include "css/properties.h"
#include "dom/css_transitions.h"

#include <cmath>
#include <cstdlib>
#include <string_view>
#include <utility>

namespace bro::dom {

using htmlayout::css::ComputedStyle;

namespace {

// The syntax a custom property is registered with; empty for any value at all.
std::string_view syntaxOf(const ComputedStyle& style, const std::string& name) {
    if (!style.registered) return {};
    const auto it = style.registered->syntax.find(name);
    if (it == style.registered->syntax.end() || it->second == "*") return {};
    return it->second;
}

bool isSizeKeyword(const std::string& v) {
    return v == "auto" || v == "min-content" || v == "max-content" || v == "fit-content";
}

struct Sized {
    std::string basis;  // empty for a plain length
    std::string sum;
};

Sized sizedOf(const std::string& v) {
    if (v.starts_with("calc-size(") && v.back() == ')') {
        int depth = 0;
        for (size_t i = 10; i < v.size(); ++i) {
            if (v[i] == '(') ++depth;
            else if (v[i] == ')') --depth;
            else if (v[i] == ',' && depth == 0) {
                std::string basis = v.substr(10, i - 10);
                while (!basis.empty() && basis.back() == ' ') basis.pop_back();
                return {std::move(basis), v.substr(i + 1, v.size() - i - 2)};
            }
        }
    }
    return {{}, v == "0" ? "0px" : v};
}

std::string numberText(float v) {
    std::string s = std::to_string(v);
    s.erase(s.find_last_not_of('0') + 1);
    if (!s.empty() && s.back() == '.') s.pop_back();
    return s;
}

}  // namespace

bool customValueBlends(const ComputedStyle& style, const std::string& name, const std::string& from, const std::string& to) {
    return !syntaxOf(style, name).empty() && TransitionManager::isInterpolable(from, to, name);
}

std::string blendCustomValue(const ComputedStyle& style, const std::string& name, const std::string& from,
                             const std::string& to, float t) {
    const std::string_view syntax = syntaxOf(style, name);
    if (syntax.empty()) return t < 0.5f ? from : to;
    std::string out = TransitionManager::interpolate(from, to, t, name);
    if (syntax == "<integer>") return std::to_string(std::lround(std::strtof(out.c_str(), nullptr)));
    return out;
}

std::string sizeEndpoint(const ComputedStyle& style, const std::string& prop, const std::string& value) {
    if ((prop != "width" && prop != "height") || !isSizeKeyword(value)) return value;
    const auto it = style.find("interpolate-size");
    if (it == style.end() || it->second != "allow-keywords") return value;
    return "calc-size(" + value + ", size)";
}

bool blendCalcSizes(const std::string& from, const std::string& to, float t, std::string& out) {
    if (!from.starts_with("calc-size(") && !to.starts_with("calc-size(")) return false;
    if (from.empty() || to.empty() || isSizeKeyword(from) || isSizeKeyword(to)) return false;
    const Sized a = sizedOf(from), b = sizedOf(to);
    if (!a.basis.empty() && !b.basis.empty() && a.basis != b.basis) return false;
    out = "calc-size(" + (a.basis.empty() ? b.basis : a.basis) + ", (" + a.sum + ") * " + numberText(1.0f - t) + " + (" + b.sum +
          ") * " + numberText(t) + ")";
    return true;
}

std::vector<std::string> completeAfterChangeStyle(const ComputedStyle& before, ComputedStyle& now,
                                                  const std::vector<std::string>& listed,
                                                  const std::function<bool(const std::string&)>& covered) {
    std::vector<std::string> added;
    const auto add = [&](const std::string& name, std::string value) {
        now[name] = std::move(value);
        added.push_back(name);
    };
    for (const std::string& name : listed) {
        if (!ComputedStyle::isCustom(name) || now.find(name) != now.end()) continue;
        const std::string *was = before.customProperty(name), *is = now.customProperty(name);
        if (was && is && *was != *is) add(name, std::string(*is));
    }
    for (const auto& [prop, value] : before) {
        if (now.find(prop) != now.end() || !covered(prop)) continue;
        if (ComputedStyle::isCustom(prop)) {
            if (const std::string* is = now.customProperty(prop)) add(prop, std::string(*is));
            continue;
        }
        if (htmlayout::css::isInherited(prop)) continue;
        std::string initial = htmlayout::css::initialValue(prop);
        if (initial.empty()) initial = cssInitialValueForProperty(prop, value);
        if (!initial.empty()) add(prop, std::move(initial));
    }
    return added;
}

}  // namespace bro::dom
