#pragma once
// Telling the page's author of CSS that does nothing: a property there is
// none of, or a value the property cannot take (css/check.h).

#include "css/parser.h"

#include <string>

namespace bro::dom {

class Element;

/// Warn of such CSS from here on; nothing is said before. `callingLine` gives
/// the script's line that is running ("" for none), for a style a script sets.
void warnOfCssProblems(std::string (*callingLine)());

/// One in a sheet (Cascade::setProblemSink), told once for each file, selector
/// and declaration.
void tellSheetProblem(const htmlayout::css::Stylesheet& sheet, const std::string& selector,
                      const htmlayout::css::Declaration& declaration);

/// Looks at one of an element's own style. False when there is no such
/// property or the value is none it takes: the declaration is ignored.
bool checkInlineDeclaration(const Element* element, const std::string& property, const std::string& value);

}  // namespace bro::dom
