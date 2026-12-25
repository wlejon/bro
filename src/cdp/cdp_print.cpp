// Page.printToPDF, over what window.print and bro.pdf.print draw with
// (bronze_host/native_pdf_print.cpp).

#include "cdp/cdp_host.h"

#include "bronze_host/host_compartment.h"
#include "bronze_host/host_printing.h"
#include "dom/document.h"
#include "engine/engine.h"
#include "pdf/write/print.h"
#include "util/string_utils.h"

#include <cmath>
#include <cstdint>
#include <string>
#include <utility>

namespace bro::cdp {

namespace {

constexpr double kInch = 96;         // CSS px
constexpr double kMargin = 1 / 2.54;  // CDP's default: a centimetre, in inches

void printToPdf(Host& h, const CallPtr& c) {
    // What bro does not print is said, not left out of the file silently.
    if (c->flag("displayHeaderFooter"))
        return h.fail(c, kServerError, "bro prints no header or footer templates; @page margin boxes do that");
    if (!c->str("pageRanges").empty()) return h.fail(c, kServerError, "bro prints every page: pageRanges is not supported");
    if (std::abs(c->num("scale", 1) - 1) > 1e-6) return h.fail(c, kServerError, "bro prints at scale 1 only");

    double width = c->num("paperWidth", 8.5) * kInch, height = c->num("paperHeight", 11) * kInch;
    const double top = c->num("marginTop", kMargin) * kInch, right = c->num("marginRight", kMargin) * kInch;
    const double bottom = c->num("marginBottom", kMargin) * kInch, left = c->num("marginLeft", kMargin) * kInch;
    const bool landscape = c->flag("landscape");
    if (landscape) std::swap(width, height);
    const auto fits = [](double v) { return v >= 48 && v <= 20000; };
    if (!fits(width) || !fits(height)) return h.fail(c, kInvalidParams, "paperWidth or paperHeight is out of range");
    if (!(top >= 0 && right >= 0 && bottom >= 0 && left >= 0) || left + right >= width || top + bottom >= height)
        return h.fail(c, kInvalidParams, "invalid print parameters: content area is empty");

    pdf::write::PrintOptions options;
    options.page.width = static_cast<float>(width);
    options.page.height = static_cast<float>(height);
    options.page.margins = {static_cast<float>(top), static_cast<float>(right), static_cast<float>(bottom),
                            static_cast<float>(left)};
    options.page.landscape = landscape;
    options.page.forceSize = options.page.forceMargins = !c->flag("preferCSSPageSize");
    options.tagged = c->flag("generateTaggedPDF", true);
    options.outline = c->flag("generateDocumentOutline");

    const WindowPage* window = h.windowOf(c);
    dom::Document* doc = window ? bronze_host::compartmentDocument(window->comp) : h.engine().document();
    if (!doc) return h.fail(c, kServerError, "There is no page");
    std::string bytes, error;
    bool made = false;
    {
        const bronze_host::CompartmentScope realm(doc);
        made = bronze_host::printDocument(*doc, options, bytes, error);
    }
    if (!made) return h.fail(c, kServerError, "Printing failed: " + error);
    const bool asStream = c->str("transferMode") == "ReturnAsStream";
    h.reply(c, object([&](JsonOut& j) {
        j.key("data").string(asStream ? std::string()
                                      : util::base64Encode(reinterpret_cast<const uint8_t*>(bytes.data()), bytes.size()));
        if (asStream) j.key("stream").string(openStream(std::move(bytes), /*binary=*/true));
    }));
}

}  // namespace

void registerPrintMethods(Host& h) { h.on("Page.printToPDF", printToPdf); }

}  // namespace bro::cdp
