// bro.pdf.open and bro.pdf.view (docs/pdf-read-api.js): PDFs read by
// src/pdf/read. A document and its pages are objects whose functions share the
// opened file; pages are numbered from 1 here and from 0 there.

#include "bronze_host/host_access.h"
#include "bronze_host/host_bro_namespaces.h"
#include "bronze_host/host_builder.h"
#include "bronze_host/host_canvas2d.h"
#include "bronze_host/host_globals_internal.h"
#include "bronze_host/host_ocr.h"
#include "bronze_host/host_pdf_internal.h"
#include "canvas/canvas_scene.h"
#include "gfx/cpu.h"
#include "pdf/read/file.h"
#include "pdf/read/info.h"
#include "pdf/read/scan.h"
#include "pdf/read/structure.h"
#include "pdf/read/text.h"

#include <algorithm>
#include <cmath>
#include <deque>
#include <filesystem>
#include <map>
#include <memory>
#include <optional>

namespace bro::bronze_host {

namespace pdfjs {

namespace {

constexpr double kSeconds = 30;                     // for any one call
constexpr uint64_t kBytes = uint64_t{2} << 30;      // decoded by it
constexpr uintmax_t kLargestFile = uintmax_t{2} << 30;

HostClass g_document;   // its handles hold an OpenedRef

} // namespace

rd::Document& begin(const OpenedRef& o) {
    if (!o->doc) ev::throwTypeError("the PDF is closed");
    o->doc->budget.begin(kSeconds, kBytes);
    return *o->doc;
}

OpenedRef openedOf(Value v) {
    const auto* o = static_cast<const OpenedRef*>(g_document.unwrap(v));
    return o ? *o : nullptr;
}

PageRef pageRef(const OpenedRef& o, int index) { return {o, begin(o).pages()[static_cast<size_t>(index)].ref.num, index}; }

int placeOf(const PageRef& p) {
    rd::Document& doc = begin(p.o);
    const int at = p.num ? doc.pageOf({p.num, 0}) : p.index;
    if (at < 0 || static_cast<size_t>(at) >= doc.pages().size()) ev::throwError("the page is no longer in the document");
    return at;
}

// ---- Values ----------------------------------------------------------------

void setBox(ObjectBuilder& b, const gfx::Rect& r) {
    b.set("x", static_cast<double>(r.left));
    b.set("y", static_cast<double>(r.top));
    b.set("width", static_cast<double>(r.width()));
    b.set("height", static_cast<double>(r.height()));
}

Value boxValue(const gfx::Rect& r) {
    ObjectBuilder b;
    setBox(b, r);
    return b.get();
}

double option(Value opts, const char* key, double other) {
    if (!ev::isObject(opts)) return other;
    const Value v = ev::getProperty(opts, key);
    if (ev::isUndefined(v)) return other;
    const double d = ev::isNumber(v) ? ev::toDouble(v) : NAN;
    if (!std::isfinite(d)) ev::throwTypeError(std::string("bro.pdf: ") + key + " is a number");
    return d;
}

bool flag(Value opts, const char* key, bool other) {
    if (!ev::isObject(opts)) return other;
    const Value v = ev::getProperty(opts, key);
    return ev::isUndefined(v) ? other : ev::toBool(v);
}

std::vector<int> pageList(Value list, size_t count) {
    if (!ev::isArray(list)) ev::throwTypeError("bro.pdf: pages are a list of numbers");
    std::vector<int> out;
    const auto n = static_cast<uint32_t>(std::min(ev::toDouble(ev::getProperty(list, "length")), 1e6));
    for (uint32_t i = 0; i < n; ++i) {
        const Value v = ev::getElement(list, i);
        const double d = ev::isNumber(v) ? ev::toDouble(v) : 0;
        if (!(d >= 1 && d <= static_cast<double>(count))) ev::throwRangeError("bro.pdf: pages are numbered from 1 to " + std::to_string(count));
        out.push_back(static_cast<int>(d) - 1);
    }
    return out;
}

std::vector<int> pagesOption(const OpenedRef& o, Value opts) {
    const size_t count = begin(o).pages().size();
    const Value list = ev::isObject(opts) ? ev::getProperty(opts, "pages") : ev::undefined();
    if (ev::isArray(list)) return pageList(list, count);
    std::vector<int> out(count);
    for (size_t i = 0; i < count; ++i) out[i] = static_cast<int>(i);
    return out;
}

// ---- What is read of it ------------------------------------------------------

namespace {

constexpr size_t kMostText = size_t{128} << 20;

size_t bytesOf(const rd::PageText& t) {
    size_t n = sizeof t + t.text.size() + t.drawings.size() * sizeof(gfx::Rect) + t.marks.size() * sizeof(rd::Mark) + t.pictures.size() * sizeof(rd::Collected::Picture);
    for (const rd::Word& w : t.words) n += sizeof w + w.text.size() + w.ends.size() * sizeof(float) + 32;
    for (const rd::Line& l : t.lines) n += sizeof l + l.text.size() + l.words.size() * sizeof(int) + 32;
    for (const rd::Paragraph& p : t.paragraphs) n += sizeof p + p.text.size() + p.lines.size() * sizeof(int) + 32;
    for (const rd::Table& table : t.tables)
        for (const auto& row : table.rows) for (const rd::Table::Cell& c : row) n += sizeof c + c.text.size();
    return n;
}

} // namespace

std::shared_ptr<const rd::PageText> textOf(const OpenedRef& o, int page) {
    rd::Document& doc = *o->doc;
    if (const auto it = o->texts.find(page); it != o->texts.end()) return it->second;
    rd::Collected all;
    rd::Interpreter run(doc, doc.pages()[static_cast<size_t>(page)], nullptr, gfx::Matrix{}, &all);
    run.contents();
    run.annotations();
    auto text = std::make_shared<const rd::PageText>(rd::layOut(std::move(all), doc.budget));
    if (doc.budget.spent()) return text;   // not all of it: another call may get further
    // Enough of them for a book to be searched again without reading it again.
    const size_t bytes = bytesOf(*text);
    o->texts[page] = text;
    o->recent.emplace_back(page, bytes);
    o->textBytes += bytes;
    while (o->textBytes > kMostText && o->recent.size() > 1) {
        o->textBytes -= o->recent.front().second;
        o->texts.erase(o->recent.front().first);
        o->recent.pop_front();
    }
    return text;
}

namespace {

rd::PageOf pageOf(const OpenedRef& o, int page) { return {textOf(o, page), o->doc->pages()[static_cast<size_t>(page)].height()}; }

} // namespace

const rd::Styles& stylesOf(const OpenedRef& o) {
    if (o->styles) return *o->styles;
    const size_t count = o->doc->pages().size(), step = std::max<size_t>(1, (count + 23) / 24);
    std::vector<rd::PageOf> some;
    for (size_t i = 0; i < count && !o->doc->budget.spent(); i += step) some.push_back(pageOf(o, static_cast<int>(i)));
    o->styles = rd::stylesOf(some);
    return *o->styles;
}

namespace {

void setFont(ObjectBuilder& b, const rd::PageText& t, int font) {
    const bool known = font >= 0 && font < static_cast<int>(t.fonts.size());
    b.set("font", known ? t.fonts[static_cast<size_t>(font)].name : std::string());
    b.set("bold", known && t.fonts[static_cast<size_t>(font)].bold);
    b.set("italic", known && t.fonts[static_cast<size_t>(font)].italic);
}

void setDestination(ObjectBuilder& b, const rd::Destination& to, const std::string& url) {
    if (to.page >= 0) b.set("page", to.page + 1);
    else b.setNull("page");
    if (to.x) b.set("toX", static_cast<double>(*to.x));
    if (to.y) b.set("toY", static_cast<double>(*to.y));
    if (url.empty()) b.setNull("url");
    else b.set("url", url);
}

Value wordValue(const rd::PageText& t, const rd::Word& w, bool characters) {
    ObjectBuilder b;
    b.set("text", w.text);
    setBox(b, w.box);
    b.set("size", static_cast<double>(w.size));
    setFont(b, t, w.font);
    b.set("angle", static_cast<double>(w.angle));
    b.set("hidden", w.hidden);
    b.set("line", w.line);
    if (characters) {
        b.set("ends", hostArrayOf(w.ends.size(), [&](size_t i) { return ev::fromDouble(w.ends[i]); }));
        b.set("rightToLeft", w.leftward);
    }
    return b.get();
}

Value lineValue(const rd::PageText&, const rd::Line& l) {
    ObjectBuilder b;
    b.set("text", l.text);
    setBox(b, l.box);
    b.set("paragraph", l.paragraph);
    b.set("words", hostArrayOf(l.words.size(), [&](size_t i) { return ev::fromDouble(l.words[i]); }));
    return b.get();
}

Value paragraphValue(const rd::PageOf& page, const rd::Paragraph& p, const rd::Styles& styles) {
    const rd::Block is = rd::blockOf(page, p, styles);
    ObjectBuilder b;
    b.set("text", p.text);
    b.set("role", std::string(rd::nameOf(is.role)));
    if (is.level) b.set("level", is.level);
    b.set("column", p.column);
    if (p.table >= 0) b.set("table", p.table);
    setBox(b, p.box);
    b.set("size", static_cast<double>(p.size));
    setFont(b, *page.text, p.font);
    b.set("lines", hostArrayOf(p.lines.size(), [&](size_t i) { return ev::fromDouble(p.lines[i]); }));
    return b.get();
}

Value tableValue(const rd::Table& t) {
    ObjectBuilder b;
    setBox(b, t.box);
    b.set("ruled", t.ruled);
    b.set("rows", hostArrayOf(t.rows.size(), [&](size_t r) {
        return hostArrayOf(t.rows[r].size(), [&](size_t c) { return ev::fromUtf8(t.rows[r][c].text); });
    }));
    b.set("cells", hostArrayOf(t.rows.size(), [&](size_t r) {
        return hostArrayOf(t.rows[r].size(), [&](size_t c) {
            const rd::Table::Cell& cell = t.rows[r][c];
            ObjectBuilder o;
            o.set("text", cell.text);
            setBox(o, cell.box);
            o.set("across", cell.across);
            o.set("down", cell.down);
            return o.get();
        });
    }));
    return b.get();
}

Value fieldValue(const rd::Field& f) {
    ObjectBuilder b;
    b.set("name", f.name);
    b.set("label", f.label);
    b.set("type", f.type);
    if (f.value.empty()) b.setNull("value");
    else if (f.value.size() == 1) b.set("value", f.value[0]);
    else b.set("value", hostArrayOf(f.value.size(), [&](size_t i) { return ev::fromUtf8(f.value[i]); }));
    if (f.type == "checkbox" || f.type == "radio") b.set("checked", f.checked);
    if (f.type == "signature") b.set("signed", f.signedAlready);
    if (f.type == "choice")
        b.set("options", hostArrayOf(f.options.size(), [&](size_t i) {
            ObjectBuilder o;
            o.set("value", f.options[i].first);
            o.set("text", f.options[i].second);
            return o.get();
        }));
    b.set("readOnly", f.readOnly);
    b.set("required", f.required);
    b.set("multiline", f.multiline);
    if (f.maxLength) b.set("maxLength", f.maxLength);
    if (f.page >= 0) b.set("page", f.page + 1);
    else b.setNull("page");
    setBox(b, f.box);
    return b.get();
}

// ---- Drawing ---------------------------------------------------------------

/// Its bitmap's size set as a script would, which empties it.
void resizeCanvas(Value canvas, int w, int h) {
    const ev::Persistent target(canvas);
    const ev::Persistent set(ev::getProperty(ev::globalValue("Reflect").value, "set"));
    for (const auto& [name, size] : {std::pair{"width", w}, std::pair{"height", h}}) {
        const ev::Persistent key(ev::fromUtf8(name));
        const Value args[] = {target.get(), key.get(), ev::fromDouble(size)};
        const ev::CallResult r = ev::call(set.get(), ev::undefined(), args);
        if (r.thrown) ev::throwValue(r.value);
    }
}

} // namespace

Drawn drawPage(const OpenedRef& o, int page, const gfx::Rect& area, const DrawOptions& how) {
    rd::Document& doc = *o->doc;
    const rd::Page& p = doc.pages()[static_cast<size_t>(page)];
    const float s = how.scale;
    const auto pixelsOf = [&](float points) { return std::max(1, static_cast<int>(std::ceil(points * s - 0.02f))); };
    Drawn out;
    out.w = pixelsOf(area.width());
    out.h = pixelsOf(area.height());
    out.pixels = std::make_shared<std::vector<uint8_t>>(static_cast<size_t>(out.w) * static_cast<size_t>(out.h) * 4, how.transparent ? uint8_t{0} : uint8_t{255});
    const auto record = [&](gfx::DisplayList& list, int w, int h, const gfx::Matrix& view) {
        gfx::Canvas canvas(list, w, h);
        rd::Interpreter run(doc, p, &canvas, view, nullptr);
        if (how.overprint) run.overprint(*how.overprint);
        run.contents();
        if (how.annotations) run.annotations();
    };
    const auto draw = [&](const gfx::DisplayList& list, int x, int y) {
        gfx::draw(list, {out.pixels->data(), static_cast<size_t>(out.w) * 4, gfx::IRect::xywh(x, y, out.w, out.h)});
    };

    // Parts of a page asked for one after another are drawn from one record of it all.
    const float x = area.left * s, y = area.top * s, w = std::ceil(p.width() * s), h = std::ceil(p.height() * s);
    const bool part = area.width() < p.width() * 0.99f || area.height() < p.height() * 0.99f;
    const bool even = std::fabs(x - std::round(x)) < 0.02f && std::fabs(y - std::round(y)) < 0.02f;
    if (part && even && area.left > -1 && area.top > -1 && w * h <= 24e6f) {
        const int left = static_cast<int>(std::lround(x)), top = static_cast<int>(std::lround(y));
        for (const Opened::Recorded& r : o->recorded)
            if (r.page == page && r.scale == s && r.annotations == how.annotations && r.overprint == how.overprint) {
                draw(*r.list, left, top);
                return out;
            }
        const auto list = std::make_shared<gfx::DisplayList>();
        record(*list, std::max(1, static_cast<int>(w)), std::max(1, static_cast<int>(h)), gfx::Matrix::scale(s, s));
        draw(*list, left, top);
        if (doc.budget.spent()) return out;
        if (o->recorded.size() >= 3) o->recorded.erase(o->recorded.begin());
        o->recorded.push_back({page, s, how.annotations, how.overprint, list});
        return out;
    }
    gfx::DisplayList list;
    record(list, out.w, out.h, gfx::Matrix::scale(s, s) * gfx::Matrix::translate(-area.left, -area.top));
    draw(list, 0, 0);
    return out;
}

/// How far the lines on a page are turned, in degrees clockwise.
static float skewOf(const OpenedRef& o, int page) {
    const rd::Page& p = o->doc->pages()[static_cast<size_t>(page)];
    DrawOptions how;
    how.scale = 1600 / std::max({p.width(), p.height(), 1.0f});
    how.annotations = false;
    const Drawn d = drawPage(o, page, {0, 0, p.width(), p.height()}, how);
    return rd::skewOf(*d.pixels, d.w, d.h);
}

Value renderPage(const PageRef& p, Value targetIn, Value opts, const gfx::Rect* region) {
    const ev::Persistent target(targetIn);
    const int first = placeOf(p);
    const float pageWidth = p.o->doc->pages()[static_cast<size_t>(first)].width(), pageHeight = p.o->doc->pages()[static_cast<size_t>(first)].height();
    gfx::Rect area = region ? *region : gfx::Rect{0, 0, pageWidth, pageHeight};
    if (!region && ev::isObject(opts)) {
        if (const ev::Persistent r(ev::getProperty(opts, "region")); ev::isObject(r.get()))
            area = gfx::Rect::xywh(static_cast<float>(option(r.get(), "x", 0)), static_cast<float>(option(r.get(), "y", 0)),
                                   static_cast<float>(option(r.get(), "width", pageWidth)), static_cast<float>(option(r.get(), "height", pageHeight)));
    }
    if (area.empty() || !area.finite()) ev::throwRangeError("page.render: there is nothing in the region");
    const double width = option(opts, "width", 0);
    const double scale = width > 0 ? width / area.width() : option(opts, "scale", 1);
    DrawOptions how;
    how.scale = static_cast<float>(scale);
    how.annotations = flag(opts, "annotations", true);
    how.transparent = flag(opts, "transparent", false);
    if (ev::isObject(opts))
        if (const Value v = ev::getProperty(opts, "overprint"); !ev::isUndefined(v)) how.overprint = ev::toBool(v);
    const double w = std::ceil(area.width() * scale - 0.02), h = std::ceil(area.height() * scale - 0.02);
    if (!(scale > 0) || !(w <= 16384) || !(h <= 16384) || w * h > 128e6)
        ev::throwRangeError("page.render: a picture is at most 16384 pixels either way and 128 million in all; choose another scale, or a region");

    // Reading the options may have run a script.
    const bool straighten = flag(opts, "straighten", false), clean = flag(opts, "despeckle", false);
    if (straighten || clean) how.transparent = false;
    const int number = placeOf(p);
    const float skew = straighten ? skewOf(p.o, number) : 0;
    const Drawn drawn = drawPage(p.o, number, area, how);
    if (clean) rd::despeckle(*drawn.pixels, drawn.w, drawn.h, how.scale);
    if (skew != 0) rd::turn(*drawn.pixels, drawn.w, drawn.h, -skew);
    const auto& pixels = drawn.pixels;
    const int pw = drawn.w, ph = drawn.h;
    if (!ev::isObject(target.get())) {
        gfx::unpremultiply(pixels->data(), pixels->data(), pixels->size() / 4);
        return makeImageDataValue(pw, ph, pixels->data());
    }
    // A context is drawn on as it is, by its transform; a canvas is made to fit.
    ev::Persistent context(target.get());
    if (!unwrapCanvas2D(context.get())) {
        const ev::Persistent get(ev::getProperty(target.get(), "getContext"));
        if (!ev::isFunction(get.get())) ev::throwTypeError("page.render: a canvas, or its 2D context, is needed");
        resizeCanvas(target.get(), pw, ph);
        const ev::Persistent kind(ev::fromUtf8("2d"));
        const Value args[] = {kind.get()};
        const ev::CallResult r = ev::call(get.get(), target.get(), args);
        if (r.thrown) ev::throwValue(r.value);
        context.set(r.value);
    }
    HostCanvas2DCell* const cell = unwrapCanvas2D(context.get());
    canvas::CanvasScene* const scene = cell ? cell->scene() : nullptr;
    if (!scene) ev::throwTypeError("page.render: the canvas has no 2D context");
    const float fw = static_cast<float>(pw), fh = static_cast<float>(ph);
    scene->drawImage(gfx::Image::wrap(pixels->data(), pw, ph, true, pixels), 0, 0, fw, fh, 0, 0, fw, fh);
    ObjectBuilder b;
    b.set("width", pw);
    b.set("height", ph);
    b.set("scale", scale);
    return b.get();
}

namespace {

Value searchDocument(const OpenedRef& o, std::span<const Value> a) {
    if (!ev::isString(argAt(a, 0))) ev::throwTypeError("search: the text to look for is needed");
    const std::string query = ev::toUtf8(a[0]);
    const ev::Persistent opts(argAt(a, 1));
    const bool matchCase = flag(opts.get(), "matchCase", false), whole = flag(opts.get(), "wholeWords", false);
    const auto most = static_cast<size_t>(std::clamp(option(opts.get(), "max", 1000), 0.0, 1e6));
    const std::vector<int> pages = pagesOption(o, opts.get());
    rd::Document& doc = begin(o);
    std::vector<std::pair<int, rd::Match>> found;
    for (const int n : pages) {
        if (found.size() >= most) break;
        if (doc.budget.spent()) {
            doc.problem("a search stopped at page " + std::to_string(n + 1) + ": it took too long");
            break;
        }
        for (rd::Match& m : rd::search(*textOf(o, n), query, matchCase, whole, most - found.size())) found.emplace_back(n, std::move(m));
    }
    return hostArrayOf(found.size(), [&](size_t i) {
        const rd::Match& m = found[i].second;
        ObjectBuilder b;
        b.set("page", found[i].first + 1);
        b.set("line", m.line);
        b.set("text", m.text);
        b.set("context", m.context);
        b.set("boxes", hostArrayOf(m.boxes.size(), [&](size_t k) { return boxValue(m.boxes[k]); }));
        return b.get();
    });
}

} // namespace

// ---- Pages and documents ---------------------------------------------------

Value pageValue(const OpenedRef& o, int index) {
    const PageRef p = pageRef(o, index);
    ObjectBuilder b;
    b.accessor("number", [p](Value, std::span<const Value>) -> Value { return ev::fromDouble(placeOf(p) + 1); });
    b.accessor("label", [p](Value, std::span<const Value>) -> Value {
        const int n = placeOf(p);
        return ev::fromUtf8(rd::pageLabel(*p.o->doc, n));
    });
    b.accessor("width", [p](Value, std::span<const Value>) -> Value {
        const int n = placeOf(p);
        return ev::fromDouble(p.o->doc->pages()[static_cast<size_t>(n)].width());
    });
    b.accessor("height", [p](Value, std::span<const Value>) -> Value {
        const int n = placeOf(p);
        return ev::fromDouble(p.o->doc->pages()[static_cast<size_t>(n)].height());
    });
    b.accessor("rotation", [p](Value, std::span<const Value>) -> Value {
        const int n = placeOf(p);
        return ev::fromDouble(p.o->doc->pages()[static_cast<size_t>(n)].rotate);
    });
    b.def("text", 0, [p](Value, std::span<const Value>) -> Value {
        const int n = placeOf(p);
        return ev::fromUtf8(textOf(p.o, n)->text);
    });
    b.def("words", 1, [p](Value, std::span<const Value> a) -> Value {
        const bool characters = flag(argAt(a, 0), "characters", false);
        const int n = placeOf(p);
        const auto t = textOf(p.o, n);
        return hostArrayOf(t->words.size(), [&](size_t i) { return wordValue(*t, t->words[i], characters); });
    });
    b.def("lines", 0, [p](Value, std::span<const Value>) -> Value {
        const int n = placeOf(p);
        const auto t = textOf(p.o, n);
        return hostArrayOf(t->lines.size(), [&](size_t i) { return lineValue(*t, t->lines[i]); });
    });
    b.def("paragraphs", 0, [p](Value, std::span<const Value>) -> Value {
        const int n = placeOf(p);
        const rd::Styles& styles = stylesOf(p.o);
        const rd::PageOf t = pageOf(p.o, n);
        return hostArrayOf(t.text->paragraphs.size(), [&](size_t i) { return paragraphValue(t, t.text->paragraphs[i], styles); });
    });
    b.def("tables", 0, [p](Value, std::span<const Value>) -> Value {
        const int n = placeOf(p);
        const auto t = textOf(p.o, n);
        return hostArrayOf(t->tables.size(), [&](size_t i) { return tableValue(t->tables[i]); });
    });
    b.def("pictures", 0, [p](Value, std::span<const Value>) -> Value {
        const int n = placeOf(p);
        const auto t = textOf(p.o, n);
        return hostArrayOf(t->pictures.size(), [&](size_t i) {
            ObjectBuilder one;
            setBox(one, t->pictures[i].box);
            one.set("pixelWidth", t->pictures[i].width);
            one.set("pixelHeight", t->pictures[i].height);
            return one.get();
        });
    });
    b.def("links", 0, [p](Value, std::span<const Value>) -> Value {
        const int n = placeOf(p);
        const std::vector<rd::Link> all = rd::links(*p.o->doc, n);
        return hostArrayOf(all.size(), [&](size_t i) {
            ObjectBuilder l;
            setBox(l, all[i].box);
            setDestination(l, all[i].to, all[i].url);
            return l.get();
        });
    });
    b.def("skew", 0, [p](Value, std::span<const Value>) -> Value {
        const int n = placeOf(p);
        // In twentieths of a degree, as it is measured.
        return ev::fromDouble(std::round(static_cast<double>(skewOf(p.o, n)) * 20) / 20);
    });
    b.def("read", 1, [p](Value, std::span<const Value> a) -> Value { return readPage(p, argAt(a, 0)); });
    b.def("render", 2, [p](Value, std::span<const Value> a) -> Value { return renderPage(p, argAt(a, 0), argAt(a, 1), nullptr); });
    definePageEditing(b, p);
    return b.get();
}

Value documentValue(const OpenedRef& o) {
    rd::Document& doc = begin(o);
    ObjectBuilder b(g_document.createInstance(std::make_unique<OpenedRef>(o)));
    b.accessor("pageCount", [o](Value, std::span<const Value>) -> Value { return ev::fromDouble(static_cast<double>(begin(o).pages().size())); });
    b.accessor("pageSizes", [o](Value, std::span<const Value>) -> Value {
        const std::vector<rd::Page>& pages = begin(o).pages();
        return hostArrayOf(pages.size(), [&](size_t i) {
            ObjectBuilder s;
            s.set("width", static_cast<double>(pages[i].width()));
            s.set("height", static_cast<double>(pages[i].height()));
            return s.get();
        });
    });
    b.set("version", doc.version());
    b.set("encrypted", doc.crypt() != nullptr);
    b.set("repaired", doc.repaired());
    b.accessor("info", [o](Value, std::span<const Value>) -> Value {
        ObjectBuilder i;
        for (const auto& [key, value] : rd::information(begin(o))) i.set(key, value);
        return i.get();
    });
    b.accessor("outline", [o](Value, std::span<const Value>) -> Value {
        const std::vector<rd::OutlineItem> all = rd::outline(begin(o));
        return hostArrayOf(all.size(), [&](size_t i) {
            ObjectBuilder e;
            e.set("title", all[i].title);
            e.set("depth", all[i].depth);
            setDestination(e, all[i].to, all[i].url);
            e.set("open", all[i].open);
            e.set("bold", all[i].bold);
            e.set("italic", all[i].italic);
            return e.get();
        });
    });
    b.accessor("fields", [o](Value, std::span<const Value>) -> Value {
        const std::vector<rd::Field> all = rd::fields(begin(o));
        return hostArrayOf(all.size(), [&](size_t i) { return fieldValue(all[i]); });
    });
    b.accessor("problems", [o](Value, std::span<const Value>) -> Value {
        const std::vector<std::string> all = begin(o).problems();
        return hostArrayOf(all.size(), [&](size_t i) { return ev::fromUtf8(all[i]); });
    });
    b.def("page", 1, [o](Value, std::span<const Value> a) -> Value {
        const size_t count = begin(o).pages().size();
        const Value v = argAt(a, 0);
        const double n = ev::isNumber(v) ? ev::toDouble(v) : 0;
        if (!(n >= 1 && n <= static_cast<double>(count)))
            ev::throwRangeError("page: they are numbered from 1 to " + std::to_string(count));
        return pageValue(o, static_cast<int>(n) - 1);
    });
    b.def("text", 1, [o](Value, std::span<const Value> a) -> Value {
        const std::vector<int> pages = pagesOption(o, argAt(a, 0));
        rd::Document& d = begin(o);
        std::string all;
        for (size_t i = 0; i < pages.size(); ++i) {
            if (d.budget.spent()) {
                d.problem("the text stops before page " + std::to_string(pages[i] + 1) + ": it took too long");
                break;
            }
            if (i) all += "\n\f\n";
            all += textOf(o, pages[i])->text;
        }
        return ev::fromUtf8(all);
    });
    b.def("headings", 1, [o](Value, std::span<const Value> a) -> Value {
        struct Found {
            int page, level;
            std::string text;
            gfx::Rect box;
        };
        const std::vector<int> pages = pagesOption(o, argAt(a, 0));
        rd::Document& d = begin(o);
        std::vector<Found> all;
        for (const int n : pages) {
            if (d.budget.spent()) {
                d.problem("the headings stop before page " + std::to_string(n + 1) + ": it took too long");
                break;
            }
            const rd::PageOf page = pageOf(o, n);
            for (const rd::Paragraph& p : page.text->paragraphs)
                if (const rd::Block is = rd::blockOf(page, p, stylesOf(o)); is.role == rd::Role::Heading) all.push_back({n, is.level, p.text, p.box});
        }
        return hostArrayOf(all.size(), [&](size_t i) {
            ObjectBuilder h;
            h.set("text", all[i].text);
            h.set("level", all[i].level);
            h.set("page", all[i].page + 1);
            setBox(h, all[i].box);
            return h.get();
        });
    });
    b.def("search", 2, [o](Value, std::span<const Value> a) -> Value { return searchDocument(o, a); });
    b.def("close", 0, [o](Value, std::span<const Value>) -> Value {
        o->changed();
        o->marks.clear();
        o->doc.reset();
        return ev::undefined();
    });
    defineArticle(b, o);
    defineEditing(b, o);
    return b.get();
}

namespace {

rd::FileBytes fileOf(Value source) {
    rd::FileBytes out;
    if (ev::isString(source)) {
        const std::string name = ev::toUtf8(source), path = readableAssetPath(name);
        std::string why;
        if (!rd::openFile(std::filesystem::path(std::u8string(path.begin(), path.end())), kLargestFile, out, why)) ev::throwError("bro.pdf.open: '" + name + "': " + why);
        return out;
    }
    const uint8_t* data = nullptr;
    size_t size = 0, each = 0;
    if (!bufferBytes(source, &data, &size, &each)) ev::throwTypeError("bro.pdf.open: a path, a typed array or an ArrayBuffer is needed");
    auto own = std::make_shared<const rd::Bytes>(data, data + size);
    out.bytes = {own->data(), own->size()};
    out.keep = std::move(own);
    return out;
}

Value openPdf(Value, std::span<const Value> a) {
    const rd::FileBytes file = fileOf(argAt(a, 0));
    std::string password;
    if (const Value opts = argAt(a, 1); ev::isObject(opts))
        if (const Value p = ev::getProperty(opts, "password"); ev::isString(p)) password = ev::toUtf8(p);
    auto o = std::make_shared<Opened>();
    std::string why;
    bool locked = false;
    o->doc = rd::Document::open(file.keep, file.bytes, password, why, locked);
    if (!o->doc) {
        const ev::Persistent message(ev::fromUtf8("bro.pdf.open: " + why));
        const Value args[] = {message.get()};
        const ev::CallResult r = ev::construct(ev::globalValue("Error").value, args);
        if (r.thrown) ev::throwValue(r.value);
        const ev::Persistent error(r.value);
        const ev::Persistent code(ev::fromUtf8(locked ? "password" : "unreadable"));
        ev::throwValue(ev::setProperty(error.get(), "code", code.get()));
    }
    return documentValue(o);
}

Value viewPdf(Value, std::span<const Value> a) {
    const ev::GlobalValue view = ev::globalValue("__bro_pdf_view");   // js/pdf_view.js
    if (!view.found || !ev::isFunction(view.value)) ev::throwError("bro.pdf.view: there is no page to show it on in a Worker");
    const ev::Persistent fn(view.value);
    const Value args[] = {argAt(a, 0), argAt(a, 1), argAt(a, 2)};
    const ev::CallResult r = ev::call(fn.get(), ev::undefined(), args);
    return r.thrown ? ev::throwValue(r.value) : r.value;
}

} // namespace

} // namespace pdfjs

void installPdfReadApi(Value broRoot) {
    const ev::Persistent bro(broRoot);
    pdfjs::g_document.install("PdfDocument", 0,
                              [](Value, std::span<const Value>) -> Value { return ev::throwTypeError("PdfDocument: use bro.pdf.open"); }, nullptr, false);
    const Value there = ev::getProperty(bro.get(), "pdf");
    const bool made = !ev::isObject(there);
    ObjectBuilder pdf(made ? ev::createObject() : there);
    pdf.def("open", 2, pdfjs::openPdf);
    pdf.def("create", 0, pdfjs::createPdf);
    pdf.def("createIdentity", 1, pdfjs::createIdentity);
    pdf.def("view", 3, pdfjs::viewPdf);
    if (made) ev::setProperty(bro.get(), "pdf", pdf.get());
}

}  // namespace bro::bronze_host
