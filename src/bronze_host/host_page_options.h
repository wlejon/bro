#pragma once

#include "embed/embed.h"

namespace bro::pdf::write { struct PageDefaults; }

namespace bro::bronze_host {

/// Letter with half-inch margins, and what the `size`, `landscape` and
/// `margins` of `options` say instead (native_pdf_print.cpp). Throws a
/// TypeError in the name of `who`.
void readPageOptions(bronze::Value options, pdf::write::PageDefaults& page, const char* who);

}  // namespace bro::bronze_host
