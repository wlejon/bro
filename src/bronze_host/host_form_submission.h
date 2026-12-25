#pragma once

#include <string>

namespace bro::dom {
class Document;
class Element;
}  // namespace bro::dom

namespace bro::bronze_host {

/// Submits a form (HTML 4.10.21.3), its validation and submit event done or
/// not wanted: gathers its entries, which fires formdata, then closes the
/// dialog it is in (method=dialog) or loads its action in its target.
void submitForm(dom::Element* form, dom::Element* submitter);

/// Loads `url`, resolved already, where `target` says: in `from`'s place, in
/// the app's page, in the <iframe> of that name, or in a new window.
void navigateTarget(dom::Document* from, const std::string& url, const std::string& target);

}  // namespace bro::bronze_host
