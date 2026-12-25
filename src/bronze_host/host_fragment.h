#pragma once

// The part of a page its URL's fragment names (HTML "scroll to the fragment").

#include <string>

namespace bro::dom {
class Document;
class Element;
}  // namespace bro::dom

namespace bro::bronze_host {

/// The element the fragment of `url` names: by id, else an <a> by name, as
/// written or percent-decoded. Null without one. The elements of shadow trees
/// are never it.
dom::Element* fragmentTarget(dom::Document* doc, const std::string& url);

/// Makes that element the document's :target.
void updateFragmentTarget(dom::Document* doc, const std::string& url);

/// The same, and brings it to the top of the view. An empty fragment, and
/// "top" where nothing has that name, are the top of the page.
void scrollToFragment(dom::Document* doc, const std::string& url);

}  // namespace bro::bronze_host
