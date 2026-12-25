#pragma once
// The values a transition or an animation runs between that need more than the
// two strings: custom properties, which blend by the syntax they are registered
// with, and sizes to and from `auto` and the other keywords (interpolate-size).

#include "css/computed_style.h"

#include <functional>
#include <string>
#include <vector>

namespace bro::dom {

/// The custom property `name` between two values: blended when it is registered
/// with a syntax, and one or the other, changing halfway, when it is not.
std::string blendCustomValue(const htmlayout::css::ComputedStyle& style, const std::string& name, const std::string& from,
                             const std::string& to, float t);
/// Whether it blends.
bool customValueBlends(const htmlayout::css::ComputedStyle& style, const std::string& name, const std::string& from,
                       const std::string& to);

/// `value` as the end of a transition of `prop`: under `interpolate-size:
/// allow-keywords` a size keyword is the calc-size() it is equal to.
std::string sizeEndpoint(const htmlayout::css::ComputedStyle& style, const std::string& prop, const std::string& value);
/// Between two sizes one of which is a calc-size(). False when neither is, or
/// when they start from different keywords.
bool blendCalcSizes(const std::string& from, const std::string& to, float t, std::string& out);

/// Writes into `now` the values of the properties a transition of `before` has
/// to end on that `now` leaves out: the initial value of one no rule sets any
/// more, and the inherited value of a custom property. `covered` says which
/// properties transition; `listed` are the names transition-property gives.
/// The names written, for the caller to take out again.
std::vector<std::string> completeAfterChangeStyle(const htmlayout::css::ComputedStyle& before, htmlayout::css::ComputedStyle& now,
                              const std::vector<std::string>& listed, const std::function<bool(const std::string&)>& covered);

}  // namespace bro::dom
