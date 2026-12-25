#pragma once

// The text in pictures, for bro.ocr and for the pages of PDFs that are scans.

#include "bronze_host/host_pdf_internal.h"
#include "ocr/read.h"

#include <string>

namespace bro::bronze_host::pdfjs {

/// The language an options object names.
std::string languageOption(Value opts);
/// A page read from its picture, within the call that was begun.
ocr::Result scanPage(const OpenedRef& o, int page, const std::string& language);
/// page.read(options).
Value readPage(const PageRef& p, Value opts);

} // namespace bro::bronze_host::pdfjs
