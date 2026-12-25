#pragma once
// Shorthands and their longhands among an element's inline declarations, which
// keep a shorthand whole as it was written: `margin: 5px` answers for
// margin-left, gives way to a later margin-top, and comes apart when one of
// its longhands is taken out.
#include "dom/string_flat_map.h"

#include <string>
#include <string_view>

namespace bro::dom {

// Does `shorthand` set everything `name`, a longhand or a narrower shorthand, does?
bool shorthandCovers(const std::string& shorthand, const std::string& name);

// Is something declared that `name`, a shorthand, covers too?
bool shorthandOverridden(const StringFlatMap& declared, const std::string& name);

// The value `name` has by the declarations of other names: a longhand's by the
// last shorthand over it, a shorthand's put together of its longhands. With its
// priority behind it; empty when none says it or it cannot be told.
std::string valueByShorthands(const StringFlatMap& declared, const std::string& name);

// Takes out what `name` covers; whether there was any.
bool eraseCovered(StringFlatMap& declared, const std::string& name);

// Takes `name` out of the shorthands over it, which leave their other longhands
// in their place (one holding a var() stays whole); whether there was one.
bool carveFromShorthands(StringFlatMap& declared, const std::string& name);

// A `style` attribute's text without its comments.
std::string withoutComments(std::string_view css);

}  // namespace bro::dom
