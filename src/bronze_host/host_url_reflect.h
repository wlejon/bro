#pragma once

// URL-valued reflected attributes and HTMLHyperlinkElementUtils
// (host_url_reflect.cpp).

#include "bronze_host/host_builder.h"

#include <string>

namespace bro::dom {
class Element;
}  // namespace bro::dom

namespace bro::bronze_host {

// The attribute `attr` of `el` as a URL: resolved against the document's base
// URL (a <base>'s href against the document's URL), "" without the attribute.
std::string reflectedUrl(const dom::Element* el, const char* attr);
// `text` against `el`'s document's base URL; `text` itself when it does not
// resolve, or names a file by its drive; "" for "".
std::string resolvedUrl(const dom::Element* el, const std::string& text);
// protocol / host / hostname / port / pathname / search / hash / origin /
// username / password, of the href (an SVG <a>'s may be its xlink:href).
void decorateUrlParts(ObjectBuilder& b);
// Those and toString(), on HTMLAnchorElement and HTMLAreaElement.
void decorateHyperlinkProto(ObjectBuilder& b);

}  // namespace bro::bronze_host
