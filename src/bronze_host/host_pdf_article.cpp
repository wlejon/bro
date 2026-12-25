// A PDF read as a whole (docs/pdf-read-api.js): as the tree of what it is made
// of or as Markdown, its figures as pictures, and held against another.

#include "bronze_host/host_globals_internal.h"
#include "bronze_host/host_ocr.h"
#include "bronze_host/host_pdf_internal.h"
#include "bronze_host/native_office.h"
#include "broimage/encode.h"
#include "gfx/canvas.h"
#include "gfx/paint.h"
#include "pdf/read/article.h"
#include "pdf/read/compare.h"
#include "pdf/read/vectors.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <system_error>
#include <utility>

namespace bro::bronze_host::pdfjs {

namespace {

rd::TextOfPage textsOf(const OpenedRef& o) {
    return [o](int page) { return o->doc && !o->doc->budget.spent() ? textOf(o, page) : nullptr; };
}

Value placeValue(const rd::Place& p) {
    ObjectBuilder b;
    b.set("page", p.page + 1);
    setBox(b, p.box);
    return b.get();
}
Value placesValue(const std::vector<rd::Place>& all) {
    return hostArrayOf(all.size(), [&](size_t i) { return placeValue(all[i]); });
}

/// The page as shapes, letters and pictures, these as fine as 144 to the inch.
rd::Vectors vectorsOf(const OpenedRef& o, int page) {
    rd::Document& doc = *o->doc;
    const rd::Page& p = doc.pages()[static_cast<size_t>(page)];
    const float s = std::min(2.0f, 4000 / std::max({p.width(), p.height(), 1.0f}));
    rd::Vectors out;
    rd::Collected letters;
    gfx::DisplayList list;
    gfx::Canvas canvas(list, std::max(1, static_cast<int>(std::ceil(p.width() * s))), std::max(1, static_cast<int>(std::ceil(p.height() * s))));
    rd::Interpreter run(doc, p, &canvas, gfx::Matrix::scale(s, s), &letters);
    run.withoutText();
    run.record(&out);
    run.contents();
    run.annotations();
    if (!out.whole) doc.problem("page " + std::to_string(page + 1) + " draws more than is kept of it as shapes");
    return out;
}

Value chartValue(const rd::Chart& c) {
    using Scale = rd::Chart::Axis::Scale;
    using Kind = rd::Chart::Series::Kind;
    const auto axis = [](const rd::Chart::Axis& a) {
        ObjectBuilder b;
        b.set("title", a.title);
        b.set("scale", std::string(a.scale == Scale::Names ? "names" : a.scale == Scale::Log ? "log" : "linear"));
        if (a.scale == Scale::Names) {
            b.set("names", hostArrayOf(a.names.size(), [&](size_t i) { return ev::fromUtf8(a.names[i]); }));
        } else {
            b.set("from", a.from);
            b.set("to", a.to);
        }
        return b.get();
    };
    const auto place = [](const rd::Chart::Axis& a, double v) {
        const auto i = static_cast<size_t>(std::max(v, 0.0));
        return a.scale == Scale::Names && i < a.names.size() ? ev::fromUtf8(a.names[i]) : ev::fromDouble(v);
    };
    ObjectBuilder b;
    b.set("x", axis(c.x));
    b.set("y", axis(c.y));
    b.set("series", hostArrayOf(c.series.size(), [&](size_t i) {
        const rd::Chart::Series& s = c.series[i];
        const auto byte = [](float v) { return static_cast<int>(std::clamp(v, 0.0f, 1.0f) * 255 + 0.5f); };
        char color[8];
        std::snprintf(color, sizeof color, "#%02x%02x%02x", static_cast<unsigned>(byte(s.color.r) & 255), static_cast<unsigned>(byte(s.color.g) & 255), static_cast<unsigned>(byte(s.color.b) & 255));
        ObjectBuilder v;
        v.set("name", s.name);
        v.set("type", std::string(s.kind == Kind::Bars ? "bars" : s.kind == Kind::Points ? "points" : "line"));
        v.set("color", std::string(color));
        v.set("points", hostArrayOf(s.values.size(), [&](size_t k) { return hostArrayOf(2, [&](size_t j) { return j ? place(c.y, s.values[k].y) : place(c.x, s.values[k].x); }); }));
        return v.get();
    }));
    return b.get();
}

Value nodeValue(const OpenedRef& o, const rd::Node& n) {
    using Kind = rd::Node::Kind;
    ObjectBuilder b;
    b.set("type", std::string(rd::nameOf(n.kind)));
    if (n.kind != Kind::Document && n.kind != Kind::List && n.kind != Kind::Table) b.set("text", n.text);
    if (n.kind == Kind::Section || n.kind == Kind::Item) b.set("level", n.level);
    if (n.kind == Kind::Item) b.set("mark", n.mark);
    if (n.kind == Kind::Table || n.kind == Kind::Figure) b.set("caption", n.caption);
    if (n.kind == Kind::Figure || n.kind == Kind::Formula) b.set("alt", n.alt);
    if (n.kind == Kind::Table) {
        b.set("rows", hostArrayOf(n.rows.size(), [&](size_t r) {
            return hostArrayOf(n.rows[r].size(), [&](size_t c) { return ev::fromUtf8(n.rows[r][c].text); });
        }));
        b.set("cells", hostArrayOf(n.rows.size(), [&](size_t r) {
            return hostArrayOf(n.rows[r].size(), [&](size_t c) {
                const rd::Node::Cell& cell = n.rows[r][c];
                ObjectBuilder v;
                v.set("text", cell.text);
                v.set("across", cell.across);
                v.set("down", cell.down);
                v.set("header", cell.header);
                return v.get();
            });
        }));
    }
    if (n.kind != Kind::Document) {
        if (!n.places.empty()) b.set("page", n.places[0].page + 1);
        else b.setNull("page");
        b.set("places", placesValue(n.places));
    }
    if (n.kind == Kind::Figure && !n.places.empty()) {
        const PageRef page = pageRef(o, n.places[0].page);
        const gfx::Rect box = n.places[0].box;
        b.def("render", 2, [page, box](Value, std::span<const Value> a) -> Value { return renderPage(page, argAt(a, 0), argAt(a, 1), &box); });
        b.def("svg", 0, [page, box, title = !n.caption.empty() ? n.caption : n.alt](Value, std::span<const Value>) -> Value {
            const int at = placeOf(page);
            return ev::fromUtf8(rd::svgOf(vectorsOf(page.o, at), box, title));
        });
        b.def("chart", 0, [page, box](Value, std::span<const Value>) -> Value {
            const int at = placeOf(page);
            const std::shared_ptr<const rd::PageText> text = textOf(page.o, at);
            const std::optional<rd::Chart> chart = rd::chartOf(vectorsOf(page.o, at), *text, box);
            return chart ? chartValue(*chart) : ev::null();
        });
    }
    if (n.kind == Kind::Document || n.kind == Kind::Section || n.kind == Kind::List)
        b.set("children", hostArrayOf(n.children.size(), [&](size_t i) { return nodeValue(o, n.children[i]); }));
    return b.get();
}

/// The document with every page that shows no text of its own read from its picture.
rd::Article scannedArticle(const OpenedRef& o, const std::vector<int>& pages, const std::string& language) {
    const auto until = std::chrono::steady_clock::now() + std::chrono::minutes(5);
    std::map<int, std::shared_ptr<const rd::PageText>> texts;
    std::vector<rd::PageOf> all;
    for (const int n : pages) {
        rd::Document& doc = begin(o);
        if (std::chrono::steady_clock::now() > until) {
            doc.problem("reading the scans stopped before page " + std::to_string(n + 1) + ": it took too long");
            break;
        }
        std::shared_ptr<const rd::PageText> text = textOf(o, n);
        if (std::all_of(text->words.begin(), text->words.end(), [](const rd::Word& w) { return w.hidden; })) {
            const ocr::Result r = scanPage(o, n, language);
            if (!r.whole) doc.problem("page " + std::to_string(n + 1) + " is not read to its end: it took too long");
            if (!r.refused.empty()) doc.problem("page " + std::to_string(n + 1) + " cannot be read: " + r.refused);
            text = r.text;
        }
        texts[n] = text;
        all.push_back({text, doc.pages()[static_cast<size_t>(n)].height()});
    }
    return rd::readArticle(begin(o), pages, [&](int page) {
        const auto it = texts.find(page);
        return it != texts.end() ? it->second : nullptr;
    }, rd::stylesOf(all), false);
}

rd::Article articleOf(const OpenedRef& o, Value opts) {
    const bool tags = flag(opts, "tags", true), scan = flag(opts, "scan", false);
    const std::string language = languageOption(opts);
    const std::vector<int> pages = pagesOption(o, opts);
    if (scan) return scannedArticle(o, pages, language);
    rd::Document& doc = begin(o);
    const rd::Styles& styles = stylesOf(o);
    rd::Article article = rd::readArticle(doc, pages, textsOf(o), styles, tags);
    if (doc.budget.spent()) doc.problem("reading the document took too long: it is not all there");
    return article;
}

void collectFigures(const rd::Node& n, std::vector<const rd::Node*>& out) {
    if (n.kind == rd::Node::Kind::Figure) out.push_back(&n);
    for (const rd::Node& c : n.children) collectFigures(c, out);
}

/// Every figure as a PNG file in `folder`; gives their names.
std::vector<std::string> writeFigures(const OpenedRef& o, const std::vector<const rd::Node*>& all, const std::string& folder) {
    std::vector<std::string> names;
    rd::Document& doc = begin(o);
    for (size_t i = 0; i < all.size() && !doc.budget.spent(); ++i) {
        std::string name;
        if (!all[i]->places.empty()) {
            const rd::Place& at = all[i]->places[0];
            const std::string wanted = folder + "/figure-" + std::to_string(i + 1) + ".png", path = officeWritePath(ev::fromUtf8(wanted), "read");
            std::error_code ec;
            std::filesystem::create_directories(std::filesystem::path(std::u8string(path.begin(), path.end())).parent_path(), ec);
            DrawOptions how;
            how.scale = std::min(2.0f, 4000 / std::max({at.box.width(), at.box.height(), 1.0f}));   // 144 to the inch
            const Drawn d = drawPage(o, at.page, at.box, how);
            gfx::unpremultiply(d.pixels->data(), d.pixels->data(), d.pixels->size() / 4);
            if (!broimage::encode_png_file(path, d.pixels->data(), d.w, d.h, 4)) ev::throwError("read: '" + path + "' cannot be written");
            name = wanted;
        }
        names.push_back(std::move(name));
    }
    return names;
}

Value read(const OpenedRef& o, Value opts) {
    std::string as = "tree", folder;
    if (ev::isObject(opts)) {
        if (const Value v = ev::getProperty(opts, "as"); ev::isString(v)) as = ev::toUtf8(v);
        if (const Value v = ev::getProperty(opts, "figures"); ev::isString(v)) folder = ev::toUtf8(v);
    }
    if (as != "tree" && as != "markdown") ev::throwTypeError("read: as is 'tree' or 'markdown'");
    const rd::Article article = articleOf(o, opts);
    if (as == "tree") {
        ObjectBuilder b(nodeValue(o, article.root));
        b.set("tagged", article.tagged);
        return b.get();
    }
    std::vector<std::string> names;
    if (!folder.empty()) {
        std::vector<const rd::Node*> figures;
        collectFigures(article.root, figures);
        names = writeFigures(o, figures, folder);
    }
    size_t next = 0;   // they are written in the order they were collected in
    return ev::fromUtf8(rd::markdown(article.root, [&](const rd::Node& f) {
        const size_t i = next++;
        if (i < names.size() && !names[i].empty()) return names[i];
        if (f.places.empty()) return std::string();
        const rd::Place& p = f.places[0];
        char text[120];
        std::snprintf(text, sizeof text, "#page=%d&rect=%.0f,%.0f,%.0f,%.0f", p.page + 1, static_cast<double>(p.box.left), static_cast<double>(p.box.top),
                      static_cast<double>(p.box.width()), static_cast<double>(p.box.height()));
        return std::string(text);
    }));
}

Value comparison(const OpenedRef& a, Value other, Value opts) {
    const OpenedRef b = openedOf(other);
    if (!b) ev::throwTypeError("compare: another PdfDocument is needed, from bro.pdf.open");
    const bool drawing = flag(opts, "drawing", true);
    rd::Document &before = begin(a), &after = begin(b);
    const rd::Comparison c = rd::compare({before, textsOf(a), stylesOf(a)}, {after, textsOf(b), stylesOf(b)}, drawing);
    ObjectBuilder out;
    out.set("same", c.whole && c.text.empty() && c.drawing.empty() && std::all_of(c.pages.begin(), c.pages.end(), [](const auto& p) { return p.first >= 0 && p.second >= 0; }));
    out.set("whole", c.whole);
    const auto setPage = [](ObjectBuilder& v, const char* key, int page) {
        if (page >= 0) v.set(key, page + 1);
        else v.setNull(key);
    };
    out.set("pages", hostArrayOf(c.pages.size(), [&](size_t i) {
        ObjectBuilder v;
        setPage(v, "before", c.pages[i].first);
        setPage(v, "after", c.pages[i].second);
        return v.get();
    }));
    out.set("text", hostArrayOf(c.text.size(), [&](size_t i) {
        const rd::TextChange& t = c.text[i];
        ObjectBuilder v;
        v.set("how", std::string(rd::nameOf(t.how)));
        v.set("before", t.before);
        v.set("after", t.after);
        v.set("beforeAt", placesValue(t.beforeAt));
        v.set("afterAt", placesValue(t.afterAt));
        return v.get();
    }));
    out.set("drawing", hostArrayOf(c.drawing.size(), [&](size_t i) {
        const rd::DrawnChange& d = c.drawing[i];
        ObjectBuilder v;
        v.set("how", std::string(rd::nameOf(d.how)));
        if (d.before.page >= 0) v.set("beforeAt", placeValue(d.before));
        else v.setNull("beforeAt");
        if (d.after.page >= 0) v.set("afterAt", placeValue(d.after));
        else v.setNull("afterAt");
        return v.get();
    }));
    return out.get();
}

} // namespace

void defineArticle(ObjectBuilder& b, const OpenedRef& o) {
    b.def("read", 1, [o](Value, std::span<const Value> a) -> Value { return read(o, argAt(a, 0)); });
    b.def("figures", 1, [o](Value, std::span<const Value> a) -> Value {
        const rd::Article article = articleOf(o, argAt(a, 0));
        std::vector<const rd::Node*> all;
        collectFigures(article.root, all);
        return hostArrayOf(all.size(), [&](size_t i) { return nodeValue(o, *all[i]); });
    });
    b.def("compare", 2, [o](Value, std::span<const Value> a) -> Value { return comparison(o, argAt(a, 0), argAt(a, 1)); });
}

} // namespace bro::bronze_host::pdfjs
