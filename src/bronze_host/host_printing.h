#pragma once

#include <string>

namespace bro::dom { class Document; }
namespace bro::pdf::write { struct PrintOptions; }

namespace bro::bronze_host {

/// Opens the system's print dialog for the PDF in `bytes` and returns; the
/// pages chosen are drawn from it at the printer's resolution. False, and
/// nothing opened, where there is nobody to ask or no such dialog
/// (platform::Dialogs::openPrintDialog).
bool printPdf(const std::string& bytes, const std::string& title);

/// `doc` as a PDF in `bytes`, its window told before and after. Its realm is
/// entered. False, with `error` saying why, when none could be made.
bool printDocument(dom::Document& doc, const pdf::write::PrintOptions& options, std::string& bytes, std::string& error);

}  // namespace bro::bronze_host
