#pragma once

// The session history: what navigates a document, `history`, and the entries a
// page and the frames in it move through together (host_history.cpp).
// documentHistory and its fellows are in host_events.h, navigateFromScript and
// reloadFromScript in host_navigation.h.

#include "bronze_host/host_builder.h"

#include <cstdint>
#include <string>

namespace bro::dom {
class Document;
class Element;
}  // namespace bro::dom

namespace bro::bronze_host {

struct Compartment;

/// The origin of every page of the app.
inline constexpr const char* kAppOrigin = "bro://app";

/// An about: page, or a data: URL's.
inline bool hasNoAddress(const std::string& url) {
    return url.compare(0, 6, "about:") == 0 || url.compare(0, 5, "data:") == 0;
}

inline std::string withoutFragment(const std::string& url) { return url.substr(0, url.find('#')); }

/// Navigates `doc` to `href` (resolved against its URL), for the link `source`
/// when one was followed. ALLOCATES.
void navigateDocumentTo(dom::Document* doc, const std::string& href, bool replace, dom::Element* source = nullptr);

/// The `history` of compartment `home`'s document.
Value makeHistory(uint64_t home);

/// Gives the document of the frame `c`, just made, its place in the history its
/// <iframe> has: an entry of its own after the last page's, or the one it was
/// loaded for.
void openFrameHistory(Compartment& c);

}  // namespace bro::bronze_host
