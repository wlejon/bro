#pragma once

#include "dom/css_transitions.h"
#include <css/cascade.h>
#include <string>
#include <vector>

namespace bro::dom {

// Parse a duration string (e.g., "0.3s", "300ms") to milliseconds.
double parseDurationMs(const std::string& val);

// Split a comma-separated CSS value list, respecting parentheses.
std::vector<std::string> splitCSS(const std::string& val);

// Build an identity transform string matching the structure of the target value.
std::string identityTransform(const std::string& target);

// Interpolate two `transform` lists at progress t (CSS Transforms 2): pairs
// sharing a primitive blend argument by argument, the rest through matrix
// decomposition. False when the pair can only flip (a singular matrix,
// percentages under a perspective, an unparseable list).
bool interpolateTransformLists(const std::string& from, const std::string& to, float t,
                               std::string& out);

// grid-template-rows and -columns (css_grid_interpolation.cpp). Each is false
// when the two lists are not of one shape: the pair then flips, or `value`
// replaces what it was to be added to.
bool isGridTrackList(const std::string& property);
bool interpolateGridTracks(const std::string& from, const std::string& to, float t, std::string& out);
bool addGridTracks(const std::string& underlying, const std::string& value, std::string& out);

// Return the CSS initial value for a property matching structure.
std::string initialValueForProperty(const std::string& prop,
                                    const std::string& newVal);

} // namespace bro::dom
