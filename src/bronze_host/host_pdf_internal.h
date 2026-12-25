#pragma once

// What the readers of a PDF (host_pdf_read.cpp) and what changes one
// (host_pdf_edit.cpp) share: the opened document behind the objects that
// scripts hold.

#include "bronze_host/host_builder.h"
#include "gfx/display_list.h"
#include "pdf/read/structure.h"
#include "pdf/read/text.h"

#include <deque>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace bro::bronze_host::pdfjs {

namespace rd = bro::pdf::read;

struct Opened {
    std::unique_ptr<rd::Document> doc;
    std::map<int, std::shared_ptr<const rd::PageText>> texts;   // of the pages asked last
    std::deque<std::pair<int, size_t>> recent;                  // those, the oldest first, and about how many bytes each
    size_t textBytes = 0;
    std::optional<rd::Styles> styles;
    bool redacted = false;                                      // it may only be saved anew
    struct Mark {
        rd::Document::State state;
        bool redacted = false;
    };
    std::vector<Mark> marks;                                    // of mark(), by their numbers
    struct Recorded {                                           // a whole page, to draw parts of
        int page = 0;
        float scale = 1;
        bool annotations = true;
        std::optional<bool> overprint;
        std::shared_ptr<const gfx::DisplayList> list;
    };
    std::vector<Recorded> recorded;

    /// Something in the document changed: what was read of it is asked again.
    void changed() {
        recorded.clear();
        texts.clear();
        recent.clear();
        textBytes = 0;
        styles.reset();
    }
};
using OpenedRef = std::shared_ptr<Opened>;

/// The document, with the time and memory of a new call. Throws when it is closed.
rd::Document& begin(const OpenedRef& o);
/// The document behind a PdfDocument, or null.
OpenedRef openedOf(Value v);
Value documentValue(const OpenedRef& o);

/// A page goes on being itself when others are put before it.
struct PageRef {
    OpenedRef o;
    int num = 0;     // of its object; 0 for one that is none
    int index = 0;   // when it was asked for
};
PageRef pageRef(const OpenedRef& o, int index);
/// Its place now, from 0, with a call begun. Throws when it was taken out.
int placeOf(const PageRef& p);
Value pageValue(const OpenedRef& o, int index);

// ---- Values ----------------------------------------------------------------

void setBox(ObjectBuilder& b, const gfx::Rect& r);
Value boxValue(const gfx::Rect& r);
/// A finite number of an options object, or `other` where it has none.
double option(Value opts, const char* key, double other);
bool flag(Value opts, const char* key, bool other);
/// Page numbers (from 1) as places from 0.
std::vector<int> pageList(Value list, size_t count);
/// The pages an option names ({pages: [1, 3]}), or all of them; from 0. Begins a call.
std::vector<int> pagesOption(const OpenedRef& o, Value opts);

// ---- What is read and drawn of it, within the call that was begun ----------

std::shared_ptr<const rd::PageText> textOf(const OpenedRef& o, int page);
/// How the document is set, from up to 24 pages all through it.
const rd::Styles& stylesOf(const OpenedRef& o);

struct DrawOptions {
    float scale = 1;            // pixels to a point
    bool annotations = true, transparent = false;
    std::optional<bool> overprint;
};
struct Drawn {
    int w = 0, h = 0;
    std::shared_ptr<std::vector<uint8_t>> pixels;   // multiplied by alpha
};
/// `area` in points, as large as the caller has made sure of.
Drawn drawPage(const OpenedRef& o, int page, const gfx::Rect& area, const DrawOptions& how);
/// page.render(target, options); of `region` where it is given.
Value renderPage(const PageRef& p, Value target, Value opts, const gfx::Rect* region);

/// read, figures and compare (host_pdf_article.cpp).
void defineArticle(ObjectBuilder& document, const OpenedRef& o);

// ---- What changes it (host_pdf_edit.cpp) -----------------------------------

void defineEditing(ObjectBuilder& document, const OpenedRef& o);
void definePageEditing(ObjectBuilder& page, const PageRef& p);
/// bro.pdf.create().
Value createPdf(Value, std::span<const Value>);
/// bro.pdf.createIdentity().
Value createIdentity(Value, std::span<const Value>);

} // namespace bro::bronze_host::pdfjs
