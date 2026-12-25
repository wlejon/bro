#pragma once
// What a keyframe's value comes to on its element: the keywords and functions
// that stand for another value, and `composite: add` and `accumulate`, which
// put it together with the value under it (Web Animations §5.4.4, CSS Values 4
// §"Combining values").

#include "dom/web_animations.h"

#include <css/computed_style.h>

#include <string>
#include <utility>
#include <vector>

namespace bro::dom {

// The declarations of one keyframe into `kf.props`, as the longhands they come
// to. `ruleOrder`: a later one wins, as in a style rule; else (a keyframe
// script made) a longhand wins over a shorthand, and a narrower shorthand over
// a wider one (Web Animations §6.6.4).
using Declarations = std::vector<std::pair<std::string, std::string>>;
void setKeyframeDeclarations(WebAnimKeyframe& kf, const Declarations& given, bool ruleOrder);

// The keyframes of one that is `bound` (WebAnimKeyframe), for this element:
// shorthands holding var() expanded, logical sides physical.
std::vector<WebAnimKeyframe> bindKeyframes(const std::vector<WebAnimKeyframe>& frames,
                                           const htmlayout::css::ComputedStyle& style,
                                           const htmlayout::css::ComputedStyle* parent);

// A CSS animation's keyframes as script reads them (CSS Animations 2 §4.3):
// computed values, and the 0% and 100% keyframes the rule leaves out or leaves
// properties out of filled in from `style`, the element's own.
std::vector<WebAnimKeyframe> computedKeyframes(const WebAnimation& animation,
                                               const htmlayout::css::ComputedStyle& style,
                                               const htmlayout::css::ComputedStyle* parent);

// Whether resolveKeyframeValue() would change it: most values stand as they are.
bool standsForAnother(const std::string& value);

// `value` of `prop` with initial, inherit, unset and revert, var() and its like,
// lengths in em, and currentcolor replaced by what they stand for.
// `style` is the element's style without this animation, `parent` its
// parent's, null at the root.
std::string resolveKeyframeValue(const std::string& prop, const std::string& value,
                                 const htmlayout::css::ComputedStyle& style,
                                 const htmlayout::css::ComputedStyle* parent);

// `value` on top of `underlying`. Where the two do not combine, `value` alone.
std::string composeValue(const std::string& prop, const std::string& underlying, const std::string& value,
                         WebAnimComposite how);

// `last` accumulated onto `value` `times` times over (iterationComposite).
std::string accumulateIterations(const std::string& prop, const std::string& last, const std::string& value,
                                 double times);

// An overshooting easing can take a value where its property has none (a width
// below 0): the nearest it has.
void clampToProperty(const std::string& prop, std::string& value);

}  // namespace bro::dom
