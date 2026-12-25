#pragma once

// What the document side of a view transition is: which documents have one
// (:active-view-transition, :active-view-transition-type()), and which
// elements a page named for it (view-transition-name, view-transition-class).
// The transition itself runs in engine/view_transitions.h.

#include <string>
#include <string_view>
#include <vector>

namespace bro::dom {

class Document;
class Element;

// `doc` has an active view transition of these types, until it is cleared.
// Its elements re-match, since any rule may ask :active-view-transition.
void setActiveViewTransition(Document* doc, std::vector<std::string> types);
void clearActiveViewTransition(Document* doc);
// The same for a document that is gone: `doc` is not touched.
void forgetActiveViewTransition(const Document* doc);
// (Any thread: a worker's documents match selectors too.)
bool hasActiveViewTransition(const Document* doc);
bool activeViewTransitionHasType(const Document* doc, std::string_view type);

// The name `el` takes part under ("" when it takes no part): its
// view-transition-name, `auto` being its id when it has one and otherwise,
// like `match-element`, a name of the element itself.
std::string viewTransitionNameOf(const Element* el);
// Its view-transition-class, as the classes it holds.
std::vector<std::string> viewTransitionClassesOf(const Element* el);

} // namespace bro::dom
