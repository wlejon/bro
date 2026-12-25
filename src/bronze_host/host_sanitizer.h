#pragma once

#include "bronze_host/host_builder.h"

namespace bro::bronze_host {

/// Sanitizer, Element.setHTML, ShadowRoot.setHTML and Document.parseHTML
/// (js/sanitizer.js).
void installSanitizerModule();

/// setHTMLUnsafe and parseHTMLUnsafe given a `sanitizer` option: whether
/// `options` has one, and `html`, a trusted sink's text, put into `target` (an
/// element or a shadow root) or, with none, into a new document, through it.
bool hasSanitizerOption(Value options);
Value setHtmlThroughSanitizer(Value target, Value html, Value options);

}  // namespace bro::bronze_host
