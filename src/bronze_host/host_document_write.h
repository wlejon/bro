#pragma once

// document.open, write, writeln and close (host_document_write.cpp).

#include "bronze_host/host_class.h"

#include <string>

namespace bro::dom { class Document; }

namespace bro::bronze_host {

/// The four members, on a document object made for `fixed` (documentFor).
void decorateDocumentWrite(ObjectBuilder& b, dom::Document* fixed);

/// `doc` emptied and made of `html`, as open(), write(html) and close() do:
/// its scripts run and its load events fire on a later task. Its realm is
/// entered.
void rewriteDocument(dom::Document* doc, const std::string& html);

}  // namespace bro::bronze_host
