#pragma once

// Members of HTMLElement and of the smaller HTML interfaces that are more than
// a reflected attribute (host_html_globals.cpp).

#include "bronze_host/host_class.h"

#include <string>

namespace bro::bronze_host {

void decorateHtmlElementProto(ObjectBuilder& b);
// `nonce`, which HTML, SVG and MathML elements all have.
void decorateNonce(ObjectBuilder& b);
void decorateTitleProto(ObjectBuilder& b);
void decorateAnchorText(ObjectBuilder& b);
void decorateScriptProto(ObjectBuilder& b);
void decorateOptionProto(ObjectBuilder& b);
void decorateProgressProto(ObjectBuilder& b);
void decorateMeterProto(ObjectBuilder& b);

// "Strip and collapse ASCII whitespace".
std::string collapseSpaces(const std::string& s);

}  // namespace bro::bronze_host
