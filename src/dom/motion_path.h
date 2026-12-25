#pragma once

// Motion Path 1: where offset-path, offset-distance, offset-rotate,
// offset-anchor and offset-position put a box. The result is a transform list
// that applies between `scale` and `transform`, about the transform-origin, so
// everything that takes an element's transform takes it with them: painting,
// hit testing, getBoundingClientRect.

#include "dom/pseudo_id.h"

#include <css/cascade.h>

#include <string>
#include <string_view>
#include <vector>

namespace htmlayout::layout { struct LayoutNode; }
namespace bro::dom { class Element; class Document; }

namespace bro::dom {

/// offset-path is set to something other than none.
bool hasOffsetPath(const htmlayout::css::ComputedStyle& style);

/// The path is placed in the containing block (every kind but path() and
/// url(), which start at the box itself), so the box moves when that one does.
bool offsetPathNeedsContainingBlock(const htmlayout::css::ComputedStyle& style);

/// The offset transform of `el`'s box (or of its ::before or ::after) with a
/// border box of `bw` x `bh`; empty without an offset-path. `style` is the one
/// being drawn, which an animation may have moved on from the element's own.
std::string offsetPathTransform(const Element* el, const htmlayout::css::ComputedStyle& style, float bw, float bh,
                                PseudoId pseudo = PseudoId::None);

/// The same from the layout tree, whose boxes are current while a layout is
/// still under way. `doc` answers url() paths and the viewport's size.
std::string offsetPathTransform(const htmlayout::layout::LayoutNode& node, const Document* doc, float bw, float bh);

/// combinedTransformString() with the offset transform in its place: the
/// whole transform list of the box.
std::string elementTransformString(const Element* el, const htmlayout::css::ComputedStyle& style, float bw, float bh,
                                   PseudoId pseudo = PseudoId::None);

/// A transform-origin or a perspective-origin as three lengths from the top
/// left (keywords as percentages, a missing depth as 0px), and written again.
bool originParts(const std::string& property, const std::string& value, std::string (&out)[3]);
std::string originText(const std::string (&parts)[3]);

/// Values between two of a motion property (offset-*), of translate, rotate or
/// scale, or of transform-origin or perspective-origin, whose shapes a
/// component-by-component blend does not join. False when the pair can only flip.
bool isMotionProperty(const std::string& property);
bool interpolateMotionValue(const std::string& property, const std::string& from, const std::string& to, float t,
                            std::string& out);

/// translate, scale or rotate as a computed style has it: the components at the
/// end that do nothing left out, calc() of lengths and percentages summed.
std::string individualTransformText(const std::string& property, const std::string& value);

/// A value split at spaces outside parentheses and quotes.
std::vector<std::string> splitValueWords(std::string_view value);

} // namespace bro::dom
