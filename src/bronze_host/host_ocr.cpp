// `bro.ocr` (docs/ocr-api.js), over ocr/read.h, and `page.read` of a PDF.

#include "bronze_host/host_ocr.h"

#include "bronze_host/host_bro_namespaces.h"
#include "bronze_host/host_builder.h"
#include "eye/eye_types.h"
#include "pdf/read/article.h"

#include <algorithm>
#include <cmath>
#include <memory>
#include <utility>

namespace bro::bronze_host {

namespace eye_detail {
bool extractImage(Value v, eye::EyeImage& out, bool allowLiveCapture, std::string& err);   // host_eye_marshal.cpp
}

namespace pdfjs {

namespace {

Value resultValue(const ocr::Result& r, bool scanned) {
    const rd::PageText& t = *r.text;
    const auto sure = [&](size_t word) { return word < r.confidence.size() ? static_cast<double>(r.confidence[word]) : 1.0; };
    ObjectBuilder b;
    b.set("text", t.text);
    b.set("markdown", r.markdown);
    b.set("words", hostArrayOf(t.words.size(), [&](size_t i) {
        const rd::Word& w = t.words[i];
        ObjectBuilder o;
        o.set("text", w.text);
        setBox(o, w.box);
        o.set("confidence", std::round(sure(i) * 1000) / 1000);
        o.set("size", static_cast<double>(w.size));
        const bool known = w.font >= 0 && w.font < static_cast<int>(t.fonts.size());
        o.set("font", known ? t.fonts[static_cast<size_t>(w.font)].name : std::string());
        o.set("bold", known && t.fonts[static_cast<size_t>(w.font)].bold);
        o.set("italic", known && t.fonts[static_cast<size_t>(w.font)].italic);
        o.set("line", w.line);
        return o.get();
    }));
    b.set("lines", hostArrayOf(t.lines.size(), [&](size_t i) {
        const rd::Line& l = t.lines[i];
        double sum = 0;
        for (const int w : l.words) sum += sure(static_cast<size_t>(w));
        ObjectBuilder o;
        o.set("text", l.text);
        setBox(o, l.box);
        o.set("confidence", l.words.empty() ? 0.0 : std::round(sum / static_cast<double>(l.words.size()) * 1000) / 1000);
        o.set("words", hostArrayOf(l.words.size(), [&](size_t k) { return ev::fromDouble(l.words[k]); }));
        return o.get();
    }));
    b.set("tables", hostArrayOf(t.tables.size(), [&](size_t i) {
        const rd::Table& table = t.tables[i];
        ObjectBuilder o;
        setBox(o, table.box);
        o.set("ruled", table.ruled);
        o.set("rows", hostArrayOf(table.rows.size(), [&](size_t y) {
            return hostArrayOf(table.rows[y].size(), [&](size_t x) { return ev::fromUtf8(table.rows[y][x].text); });
        }));
        return o.get();
    }));
    b.set("skew", std::round(static_cast<double>(r.skew) * 20) / 20);
    b.set("scanned", scanned);
    b.set("complete", r.whole);
    if (r.refused.empty()) b.setNull("refused");
    else b.set("refused", r.refused);
    if (!scanned) {
        b.setNull("picture");
        return b.get();
    }
    const auto rounded = [](float v) { return std::round(static_cast<double>(v) * 100) / 100; };
    ObjectBuilder picture;
    picture.set("letterHeight", rounded(r.judged.high));
    picture.set("stroke", rounded(r.judged.stroke));
    picture.set("blur", rounded(r.judged.blur));
    picture.set("noise", rounded(r.judged.noise));
    picture.set("dpi", std::round(static_cast<double>(r.judged.dpi)));
    picture.set("misfit", rounded(r.fit));
    b.set("picture", picture.get());
    return b.get();
}

/// What a canvas shows, as an ImageData.
Value pixelsOfCanvas(Value canvas, Value getContext) {
    const ev::Persistent target(canvas), get(getContext), kind(ev::fromUtf8("2d"));
    const Value how[] = {kind.get()};
    const ev::CallResult made = ev::call(get.get(), target.get(), how);
    if (made.thrown) ev::throwValue(made.value);
    if (!ev::isObject(made.value)) ev::throwTypeError("bro.ocr.read: the canvas has no 2D context; take its picture first (createImageBitmap)");
    const ev::Persistent context(made.value), read(ev::getProperty(context.get(), "getImageData"));
    const Value area[] = {ev::fromDouble(0), ev::fromDouble(0), ev::getProperty(target.get(), "width"), ev::getProperty(target.get(), "height")};
    const ev::CallResult r = ev::call(read.get(), context.get(), area);
    return r.thrown ? ev::throwValue(r.value) : r.value;
}

Value readPicture(Value, std::span<const Value> a) {
    const ev::Persistent opts(argAt(a, 1));
    ev::Persistent source(argAt(a, 0));
    if (ev::isObject(source.get())) {
        // A page of a PDF reads itself.
        if (const ev::Persistent own(ev::getProperty(source.get(), "read")); ev::isFunction(own.get())) {
            const ev::Persistent how(ev::createObject()), lang(ev::fromUtf8(languageOption(opts.get())));
            ev::setProperty(how.get(), "scan", ev::fromBool(true));
            ev::setProperty(how.get(), "lang", lang.get());
            const Value args[] = {how.get()};
            const ev::CallResult r = ev::call(own.get(), source.get(), args);
            return r.thrown ? ev::throwValue(r.value) : r.value;
        }
        if (const ev::Persistent get(ev::getProperty(source.get(), "getContext")); ev::isFunction(get.get())) source.set(pixelsOfCanvas(source.get(), get.get()));
    }
    ocr::Options how;
    how.language = languageOption(opts.get());
    eye::EyeImage picture;
    std::string why;
    if (!eye_detail::extractImage(source.get(), picture, true, why)) ev::throwTypeError("bro.ocr.read: " + why);
    if (static_cast<double>(picture.width) * picture.height > 128e6) ev::throwRangeError("bro.ocr.read: a picture is at most 128 million pixels");
    return resultValue(ocr::read(picture.rgba.data(), picture.width, picture.height, how), true);
}

} // namespace

std::string languageOption(Value opts) {
    if (!ev::isObject(opts)) return "en";
    const Value v = ev::getProperty(opts, "lang");
    if (ev::isUndefined(v)) return "en";
    const std::string s = ev::isString(v) ? ev::toUtf8(v) : std::string();
    const bool good = !s.empty() && s.size() <= 32 && std::all_of(s.begin(), s.end(), [](char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '-' || c == '_' || c == '+'; });
    if (!good) ev::throwTypeError("lang is a language such as 'en', or several: 'en+de'");
    return s;
}

ocr::Result scanPage(const OpenedRef& o, int page, const std::string& language) {
    const rd::Page& p = o->doc->pages()[static_cast<size_t>(page)];
    DrawOptions draw;
    draw.scale = std::min(3.0f, 8000 / std::max({p.width(), p.height(), 1.0f}));   // 216 to the inch
    const Drawn d = drawPage(o, page, {0, 0, p.width(), p.height()}, draw);
    ocr::Options how;
    how.language = language;
    how.scale = draw.scale;
    return ocr::read(d.pixels->data(), d.w, d.h, how);
}

Value readPage(const PageRef& p, Value opts) {
    const std::string language = languageOption(opts);
    const Value asked = ev::isObject(opts) ? ev::getProperty(opts, "scan") : ev::undefined();
    const bool given = !ev::isUndefined(asked), wanted = given && ev::toBool(asked);
    const int n = placeOf(p);
    const std::shared_ptr<const rd::PageText> own = textOf(p.o, n);
    const bool says = std::any_of(own->words.begin(), own->words.end(), [](const rd::Word& w) { return !w.hidden; });
    if (given ? wanted : !says) return resultValue(scanPage(p.o, n, language), true);
    ocr::Result r;
    r.text = own;
    const rd::Page& page = p.o->doc->pages()[static_cast<size_t>(n)];
    r.markdown = rd::markdown(rd::articleOfPage({own, page.height()}, page.width(), stylesOf(p.o)), [](const rd::Node&) { return std::string(); });
    return resultValue(r, false);
}

} // namespace pdfjs

void installOcrApi(Value broRoot) {
    const ev::Persistent bro(broRoot);
    ObjectBuilder ocr;
    ocr.def("read", 2, pdfjs::readPicture);
    ev::setProperty(bro.get(), "ocr", ocr.get());
}

} // namespace bro::bronze_host
