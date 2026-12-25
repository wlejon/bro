// What changes a PDF that is open (docs/pdf-read-api.js), over src/pdf/edit:
// its pages, form, annotations and information, redaction, signatures, and
// saving.

#include "bronze_host/host_access.h"
#include "bronze_host/host_globals_internal.h"
#include "bronze_host/host_pdf_internal.h"
#include "bronze_host/native_office.h"
#include "pdf/edit/annotations.h"
#include "pdf/edit/forms.h"
#include "pdf/edit/pages.h"
#include "pdf/edit/redact.h"
#include "pdf/edit/save.h"
#include "pdf/edit/sign.h"
#include "pdf/edit/signatures.h"
#include "pdf/read/file.h"
#include "pdf/read/info.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <system_error>
#include <utility>

namespace bro::bronze_host::pdfjs {

namespace {

namespace edit = bro::pdf::edit;

/// What `f` gives; what it refuses is thrown to the script, as `what: why`.
template <class F> auto attempt(const std::string& what, F&& f) {
    std::string why;
    try {
        return f();
    } catch (const edit::Refused& r) {
        why = r.why;
    }
    ev::throwError(what + ": " + why);
}

bool given(Value v) { return !v.isUndefined() && !v.isNull(); }

std::string textOption(Value opts, const char* key, const std::string& other) {
    const Value v = ev::getProperty(opts, key);
    if (!given(v)) return v.isNull() ? std::string() : other;
    if (!ev::isString(v)) ev::throwTypeError(std::string("bro.pdf: ") + key + " is a string");
    return ev::toUtf8(v);
}

uint32_t lengthOf(Value list) { return static_cast<uint32_t>(std::clamp(ev::toDouble(ev::getProperty(list, "length")), 0.0, 4e9)); }

// ---- Colours ----------------------------------------------------------------

std::string hexOf(const gfx::Color& c) {
    const auto byte = [](float v) { return static_cast<unsigned>(std::lround(std::clamp(v, 0.0f, 1.0f) * 255)); };
    char text[16];
    std::snprintf(text, sizeof text, "#%02x%02x%02x", byte(c.r), byte(c.g), byte(c.b));
    return text;
}

std::optional<gfx::Color> colourOption(Value opts, const char* key, const std::optional<gfx::Color>& other) {
    const Value v = ev::getProperty(opts, key);
    if (v.isUndefined()) return other;
    if (v.isNull()) return std::nullopt;
    std::string s = ev::isString(v) ? ev::toUtf8(v) : std::string();
    if (s.size() == 4 && s[0] == '#') s = {'#', s[1], s[1], s[2], s[2], s[3], s[3]};
    const bool good = s.size() == 7 && s[0] == '#' && std::all_of(s.begin() + 1, s.end(), [](unsigned char c) { return std::isxdigit(c) != 0; });
    if (!good) ev::throwTypeError(std::string("bro.pdf: ") + key + " is a colour as '#rrggbb', or null");
    const long n = std::strtol(s.c_str() + 1, nullptr, 16);
    return gfx::Color{static_cast<float>(n >> 16 & 255) / 255, static_cast<float>(n >> 8 & 255) / 255, static_cast<float>(n & 255) / 255, 1};
}

// ---- Boxes and points -------------------------------------------------------

gfx::Rect boxOf(Value v) {
    if (!ev::isObject(v)) ev::throwTypeError("bro.pdf: a box is {x, y, width, height}");
    const auto f = [&](const char* key) { return static_cast<float>(option(v, key, 0)); };
    return gfx::Rect::xywh(f("x"), f("y"), f("width"), f("height"));
}

/// One box, a list of them, or what search() gives, which has its own.
void boxesOf(Value v, std::vector<gfx::Rect>& out, int depth = 0) {
    if (ev::isArray(v) && depth < 3) {
        const uint32_t n = lengthOf(v);
        for (uint32_t i = 0; i < n && out.size() < 100'000; ++i) boxesOf(ev::getElement(v, i), out, depth + 1);
        return;
    }
    if (ev::isObject(v))
        if (const Value own = ev::getProperty(v, "boxes"); ev::isArray(own) && depth < 3) return boxesOf(own, out, depth + 1);
    out.push_back(boxOf(v));
}

gfx::Point pointOf(Value v) {
    double x = NAN, y = NAN;
    if (ev::isArray(v)) {
        x = ev::toDouble(ev::getElement(v, 0));
        y = ev::toDouble(ev::getElement(v, 1));
    } else if (ev::isObject(v)) {
        x = option(v, "x", NAN);
        y = option(v, "y", NAN);
    }
    if (!std::isfinite(x) || !std::isfinite(y)) ev::throwTypeError("bro.pdf: a point is [x, y]");
    return {static_cast<float>(x), static_cast<float>(y)};
}

std::vector<gfx::Point> pointsOf(Value v) {
    if (!ev::isArray(v)) ev::throwTypeError("bro.pdf: points are a list of [x, y]");
    std::vector<gfx::Point> out;
    const uint32_t n = std::min(lengthOf(v), 200'001u);
    for (uint32_t i = 0; i < n; ++i) out.push_back(pointOf(ev::getElement(v, i)));
    return out;
}

Value pointsValue(const std::vector<gfx::Point>& points) {
    return hostArrayOf(points.size(), [&](size_t i) {
        return hostArrayOf(2, [&](size_t k) { return ev::fromDouble(k ? points[i].y : points[i].x); });
    });
}

// ---- Annotations -------------------------------------------------------------

bool isLine(const std::string& type) { return type == "line" || type == "polyline" || type == "polygon"; }

Value annotationValue(const edit::Annotation& a) {
    ObjectBuilder b;
    b.set("id", a.id);
    b.set("type", a.type);
    setBox(b, a.box);
    b.set("text", a.contents);
    b.set("author", a.author);
    if (!a.subject.empty()) b.set("subject", a.subject);
    b.set("created", a.created);
    b.set("modified", a.modified);
    const auto colour = [&](const char* key, const std::optional<gfx::Color>& c) {
        if (c) b.set(key, hexOf(*c));
        else b.setNull(key);
    };
    colour("color", a.color);
    colour("fill", a.fill);
    b.set("opacity", static_cast<double>(a.opacity));
    b.set("lineWidth", static_cast<double>(a.width));
    b.set("hidden", a.hidden);
    if (a.type == "text") b.set("size", static_cast<double>(a.size));
    if (!a.icon.empty()) b.set("icon", a.icon);
    if (!a.boxes.empty()) b.set("boxes", hostArrayOf(a.boxes.size(), [&](size_t i) { return boxValue(a.boxes[i]); }));
    if (a.type == "ink") b.set("strokes", hostArrayOf(a.strokes.size(), [&](size_t i) { return pointsValue(a.strokes[i]); }));
    else if (!a.strokes.empty()) b.set("points", pointsValue(a.strokes[0]));
    if (a.replyTo) b.set("replyTo", a.replyTo);
    if (a.type == "link") {
        if (a.page >= 0) b.set("page", a.page + 1);
        else b.setNull("page");
        if (a.url.empty()) b.setNull("url");
        else b.set("url", a.url);
    }
    return b.get();
}

/// The pixels of an ImageData or an ImageBitmap.
void readPicture(Value v, edit::Annotation& a) {
    if (const HostImageBitmap* bitmap = hostImageBitmapOf(v)) {
        const uint8_t* px = bitmap->rgba();
        if (!px) ev::throwTypeError("page.annotate: the ImageBitmap is closed");
        a.pixelsWide = bitmap->width;
        a.pixelsHigh = bitmap->height;
        a.pixels.assign(px, px + static_cast<size_t>(a.pixelsWide) * static_cast<size_t>(a.pixelsHigh) * 4);
        return;
    }
    const double w = ev::isObject(v) ? option(v, "width", 0) : 0, h = ev::isObject(v) ? option(v, "height", 0) : 0;
    const Value data = ev::isObject(v) ? ev::getProperty(v, "data") : ev::undefined();
    const uint8_t* px = nullptr;
    size_t size = 0, each = 0;
    if (!(w >= 1 && h >= 1 && w * h <= 64e6) || !bufferBytes(data, &px, &size, &each) || size < static_cast<size_t>(w) * static_cast<size_t>(h) * 4)
        ev::throwTypeError("page.annotate: image is an ImageData or an ImageBitmap");
    a.pixelsWide = static_cast<int>(w);
    a.pixelsHigh = static_cast<int>(h);
    a.pixels.assign(px, px + static_cast<size_t>(w) * static_cast<size_t>(h) * 4);
}

/// `spec` over `a`, which is what there is already (with an id) or a new one.
/// `moved` when the change leaves its look as it is.
edit::Annotation readAnnotation(Value spec, edit::Annotation a, bool& moved) {
    const bool old = a.id != 0;
    const auto has = [&](const char* key) { return !ev::getProperty(spec, key).isUndefined(); };
    if (!old) {
        a.type = textOption(spec, "type", "");
        a.width = a.type == "text" ? 0.0f : a.type == "ink" ? 2.0f : 1.0f;
        if (a.type == "highlight") a.color = gfx::Color{1, 0.9f, 0.2f, 1};
        else if (a.type == "underline" || a.type == "squiggly") a.color = gfx::Color{0.1f, 0.6f, 0.2f, 1};
        else if (a.type == "strikeout" || a.type == "ink") a.color = gfx::Color{0.85f, 0.1f, 0.1f, 1};
    } else if (has("type") && textOption(spec, "type", "") != a.type) {
        ev::throwTypeError("page.annotate: an annotation stays of its type, which is '" + a.type + "'");
    }
    moved = old && a.type != "text";
    for (const char* key : {"color", "fill", "opacity", "lineWidth", "size", "font", "bold", "image", "boxes", "strokes", "points"}) moved = moved && !has(key);
    if (a.type == "stamp" && has("text")) moved = false;

    const gfx::Rect before = a.box;
    a.box = gfx::Rect::xywh(static_cast<float>(option(spec, "x", before.left)), static_cast<float>(option(spec, "y", before.top)),
                            static_cast<float>(option(spec, "width", before.width())), static_cast<float>(option(spec, "height", before.height())));
    // What is made of points moves with its box.
    const float dx = a.box.left - before.left, dy = a.box.top - before.top;
    if (old && !has("boxes")) for (gfx::Rect& r : a.boxes) r = r.offset(dx, dy);
    if (old && !has("strokes") && !has("points")) for (auto& s : a.strokes) for (gfx::Point& p : s) p = p + gfx::Point{dx, dy};
    if (const Value v = ev::getProperty(spec, "boxes"); given(v)) {
        a.boxes.clear();
        boxesOf(v, a.boxes);
    }
    if (const Value v = ev::getProperty(spec, "strokes"); given(v)) {
        if (!ev::isArray(v)) ev::throwTypeError("page.annotate: strokes are a list of lists of points");
        a.strokes.clear();
        const uint32_t n = std::min(lengthOf(v), 100'000u);
        for (uint32_t i = 0; i < n; ++i) a.strokes.push_back(pointsOf(ev::getElement(v, i)));
    }
    if (const Value v = ev::getProperty(spec, "points"); given(v)) {
        if (!isLine(a.type)) ev::throwTypeError("page.annotate: points are for a line, a polyline or a polygon");
        a.strokes = {pointsOf(v)};
    }
    a.contents = textOption(spec, "text", a.contents);
    a.author = textOption(spec, "author", a.author);
    a.subject = textOption(spec, "subject", a.subject);
    a.icon = textOption(spec, "icon", a.icon);
    a.font = textOption(spec, "font", old ? "" : a.font);
    a.color = colourOption(spec, "color", a.color);
    a.fill = colourOption(spec, "fill", a.fill);
    a.opacity = static_cast<float>(std::clamp(option(spec, "opacity", a.opacity), 0.0, 1.0));
    a.width = static_cast<float>(std::clamp(option(spec, "lineWidth", a.width), 0.0, 200.0));
    a.size = static_cast<float>(std::clamp(option(spec, "size", a.size), 1.0, 1000.0));
    a.bold = flag(spec, "bold", a.bold);
    a.hidden = flag(spec, "hidden", a.hidden);
    a.replyTo = static_cast<int>(std::clamp(option(spec, "replyTo", a.replyTo), 0.0, 1e9));
    if (const Value v = ev::getProperty(spec, "image"); given(v)) readPicture(v, a);
    if (has("url")) {
        a.url = textOption(spec, "url", "");
        a.page = -1;
    }
    if (const double page = option(spec, "page", 0); page >= 1) {
        a.page = static_cast<int>(std::min(page, 1e9)) - 1;
        a.url.clear();
    }
    return a;
}

Value annotate(const PageRef& p, Value spec) {
    if (!ev::isObject(spec)) ev::throwTypeError("page.annotate: what to add is an object with a type");
    const int id = static_cast<int>(std::clamp(option(spec, "id", 0), 0.0, 1e9));
    edit::Annotation a;
    if (id) {
        placeOf(p);
        const auto all = attempt("page.annotate", [&] { return edit::annotations(*p.o->doc, placeOf(p)); });
        const auto it = std::find_if(all.begin(), all.end(), [&](const edit::Annotation& o) { return o.id == id; });
        if (it == all.end()) ev::throwError("page.annotate: there is no annotation " + std::to_string(id) + " on the page");
        a = *it;
    }
    bool moved = false;
    edit::Annotation was = a;
    a = readAnnotation(spec, std::move(a), moved);
    const int at = placeOf(p);   // reading it may have run a script
    was.font.clear();            // a change is set in Arial where it names no font
    if (id && a.type == "text" && a.box.width() == was.box.width() && a.box.height() == was.box.height() && (a.contents != was.contents || a.size != was.size || a.bold != was.bold || !a.font.empty()))
        a.box = attempt("page.annotate", [&] { return edit::regrown(*p.o->doc, was, a); });
    const int made = attempt("page.annotate", [&] { return edit::annotate(*p.o->doc, at, a, moved); });
    p.o->changed();
    return ev::fromDouble(made);
}

// ---- Forms -------------------------------------------------------------------

Value fillForm(const OpenedRef& o, Value values) {
    if (!ev::isObject(values)) ev::throwTypeError("fill: an object of the fields' names and their values is needed");
    std::vector<std::pair<std::string, edit::FieldValue>> all;
    const auto wordOf = [](Value v, const std::string& name) {
        if (ev::isString(v) || ev::isNumber(v)) return ev::toUtf8(v);
        ev::throwTypeError("fill: the value of '" + name + "' is a string, a boolean, a list of strings, or null");
    };
    for (const std::string& name : officeKeys(values)) {
        const Value v = ev::getProperty(values, name);
        edit::FieldValue value;
        if (v.isUndefined()) continue;
        if (v.isBool()) value.on = v.asBool();
        else if (ev::isArray(v)) {
            const uint32_t n = std::min(lengthOf(v), 100'000u);
            for (uint32_t i = 0; i < n; ++i) value.text.push_back(wordOf(ev::getElement(v, i), name));
        } else if (!v.isNull()) value.text.push_back(wordOf(v, name));
        if (value.text.size() == 1 && value.text[0].empty()) value.text.clear();
        all.emplace_back(name, std::move(value));
    }
    rd::Document& doc = begin(o);
    attempt("fill", [&] { edit::fill(doc, all); });
    o->changed();
    return ev::undefined();
}

// ---- Saving --------------------------------------------------------------------

int permissionsOf(Value list) {
    static constexpr std::pair<const char*, int> kBits[] = {{"print", 1 << 2 | 1 << 11}, {"modify", 1 << 3}, {"copy", 1 << 4}, {"annotate", 1 << 5},
                                                            {"fill", 1 << 8}, {"assemble", 1 << 10}};
    int bits = static_cast<int>(0xFFFFF0C0u) | 1 << 9;   // read aloud, always
    const uint32_t n = std::min(lengthOf(list), 100u);
    for (uint32_t i = 0; i < n; ++i) {
        const Value v = ev::getElement(list, i);
        const std::string name = ev::isString(v) ? ev::toUtf8(v) : std::string();
        const auto it = std::find_if(std::begin(kBits), std::end(kBits), [&](const auto& b) { return name == b.first; });
        if (it == std::end(kBits)) ev::throwTypeError("save: allow is a list of 'print', 'copy', 'modify', 'annotate', 'fill' and 'assemble'");
        bits |= it->second;
    }
    return bits;
}

/// Beside the file first, so that one that cannot be finished leaves the old.
bool writeFile(const std::string& path, const std::string& bytes) {
    namespace fs = std::filesystem;
    const fs::path to(std::u8string(path.begin(), path.end()));
    fs::path beside = to;
    beside += ".part";
    {
        std::ofstream f(beside, std::ios::binary | std::ios::trunc);
        f.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
        f.close();
        if (!f) {
            std::error_code ignored;
            fs::remove(beside, ignored);
            return false;
        }
    }
    return rd::replaceFile(beside, to);
}

Value save(const OpenedRef& o, Value opts) {
    edit::SaveOptions options;
    std::string path;
    Value incremental = ev::undefined();
    if (ev::isObject(opts)) {
        if (const Value v = ev::getProperty(opts, "path"); given(v)) path = officeWritePath(v, "save");
        for (const auto& [key, to] : {std::pair{"password", &options.password}, std::pair{"ownerPassword", &options.ownerPassword}})
            if (const Value v = ev::getProperty(opts, key); !v.isUndefined()) *to = textOption(opts, key, "");
        if (const Value v = ev::getProperty(opts, "allow"); given(v)) {
            if (!ev::isArray(v)) ev::throwTypeError("save: allow is a list");
            if (!options.password && !options.ownerPassword) ev::throwTypeError("save: what is allowed goes with a password or an ownerPassword");
            options.permissions = permissionsOf(v);
        }
        incremental = ev::getProperty(opts, "incremental");
    }
    rd::Document& doc = begin(o);
    options.scrub = o->redacted;
    if (incremental.isUndefined()) {   // signatures hold only over the file as it is
        const bool anew = o->redacted || doc.repaired() || options.password || options.ownerPassword;
        const auto fields = anew ? std::vector<rd::Field>() : rd::fields(doc);
        options.incremental = std::any_of(fields.begin(), fields.end(), [](const rd::Field& f) { return f.signedAlready; });
    } else {
        options.incremental = ev::toBool(incremental);
    }
    const std::string bytes = attempt("save", [&] { return edit::save(doc, options); });
    if (path.empty()) return officeUint8(bytes);
    if (!writeFile(path, bytes)) ev::throwError("save: '" + path + "' cannot be written");
    return ev::fromUtf8(path);
}

// ---- Pages of documents ----------------------------------------------------------

std::vector<int> everyPage(rd::Document& doc) {
    std::vector<int> all(doc.pages().size());
    for (size_t i = 0; i < all.size(); ++i) all[i] = static_cast<int>(i);
    return all;
}

/// `at` of the options as a place from 0; behind the last without one.
int placeOption(Value opts, size_t count) {
    const double at = option(opts, "at", static_cast<double>(count) + 1);
    if (!(at >= 1 && at <= static_cast<double>(count) + 1)) ev::throwRangeError("bro.pdf: at is a page from 1 to " + std::to_string(count + 1));
    return static_cast<int>(at) - 1;
}

Value append(const OpenedRef& o, Value other, Value opts) {
    const OpenedRef from = openedOf(other);
    if (!from) ev::throwTypeError("append: another PdfDocument is needed, from bro.pdf.open");
    const Value list = ev::isObject(opts) ? ev::getProperty(opts, "pages") : ev::undefined();
    const std::vector<int> pages = given(list) ? pageList(list, begin(from).pages().size()) : everyPage(begin(from));
    const int at = placeOption(opts, begin(o).pages().size());
    // A document into itself: its pages as they are now.
    OpenedRef source = from;
    if (from == o) {
        source = std::make_shared<Opened>();
        source->doc = attempt("append", [&] {
            auto copy = edit::blank();
            edit::insert(*copy, *o->doc, everyPage(*o->doc), 0);
            return copy;
        });
    }
    rd::Document &to = begin(o), &with = begin(source);
    attempt("append", [&] { edit::insert(to, with, pages, at); });
    o->changed();
    o->redacted = o->redacted || source->redacted;
    return ev::undefined();
}

Value extract(const OpenedRef& o, Value list) {
    if (!ev::isArray(list)) ev::throwTypeError("extract: a list of page numbers is needed");
    const std::vector<int> pages = pageList(list, begin(o).pages().size());
    if (pages.empty()) ev::throwRangeError("extract: a document has at least one page");
    auto made = std::make_shared<Opened>();
    rd::Document& doc = begin(o);
    made->doc = attempt("extract", [&] {
        auto out = edit::blank();
        out->budget.begin(30, uint64_t{2} << 30);
        edit::insert(*out, doc, pages, 0);
        std::vector<std::pair<std::string, std::string>> info;
        for (const auto& [key, value] : rd::information(doc)) if (key != "CreationDate" && key != "ModDate") info.emplace_back(key, value);
        edit::setInformation(*out, info);
        return out;
    });
    made->redacted = o->redacted;
    return documentValue(made);
}

// ---- Signatures ------------------------------------------------------------------

/// A file named by a path, or its bytes.
std::string smallFile(Value v, const char* what) {
    std::string out;
    const uint8_t* data = nullptr;
    size_t size = 0, each = 0;
    if (ev::isString(v)) {
        const std::string name = ev::toUtf8(v);
        if (name.compare(0, 11, "-----BEGIN ") == 0) return name;
        const std::string path = readableAssetPath(name);
        std::ifstream in(std::filesystem::path(std::u8string(path.begin(), path.end())), std::ios::binary);
        char part[4096];
        while (in && out.size() < (size_t{1} << 25)) {
            in.read(part, sizeof part);
            out.append(part, static_cast<size_t>(in.gcount()));
        }
        if (out.empty()) ev::throwError(std::string("sign: ") + what + " '" + name + "' cannot be read");
    } else if (bufferBytes(v, &data, &size, &each)) {
        out.assign(reinterpret_cast<const char*>(data), size);
    } else {
        ev::throwTypeError(std::string("sign: ") + what + " is a path, bytes, or PEM");
    }
    return out;
}

Value signPdf(const OpenedRef& o, Value opts) {
    if (!ev::isObject(opts)) ev::throwTypeError("sign: options with a certificate are needed");
    edit::SignOptions s;
    s.certificate = smallFile(ev::getProperty(opts, "certificate"), "certificate");
    if (const Value v = ev::getProperty(opts, "key"); given(v)) s.key = smallFile(v, "key");
    s.password = textOption(opts, "password", "");
    s.name = textOption(opts, "name", "");
    s.reason = textOption(opts, "reason", "");
    s.location = textOption(opts, "location", "");
    s.contact = textOption(opts, "contact", "");
    s.field = textOption(opts, "field", "");
    s.text = textOption(opts, "text", "");
    s.page = static_cast<int>(std::clamp(option(opts, "page", 1), 0.0, 1e9)) - 1;
    s.box = boxOf(opts);
    if (!s.box.finite()) ev::throwRangeError("sign: the box is of numbers");
    if (const Value v = ev::getProperty(opts, "image"); given(v)) {
        edit::Annotation picture;
        readPicture(v, picture);
        s.pixels = std::move(picture.pixels);
        s.pixelsWide = picture.pixelsWide;
        s.pixelsHigh = picture.pixelsHigh;
    }
    if (const std::string allow = textOption(opts, "certify", ""); !allow.empty()) {
        s.certify = allow == "nothing" ? 1 : allow == "fill" ? 2 : allow == "annotate" ? 3 : 0;
        if (!s.certify) ev::throwTypeError("sign: certify says what may be done afterwards: 'nothing', 'fill' or 'annotate'");
    }
    std::string path;
    if (const Value v = ev::getProperty(opts, "path"); given(v)) path = officeWritePath(v, "sign");
    rd::Document& doc = begin(o);
    s.scrub = o->redacted;
    const std::string bytes = attempt("sign", [&] { return edit::sign(doc, s); });
    o->changed();
    if (path.empty()) return officeUint8(bytes);
    if (!writeFile(path, bytes)) ev::throwError("sign: '" + path + "' cannot be written");
    return ev::fromUtf8(path);
}

Value changeValue(const edit::Change& c) {
    ObjectBuilder b;
    b.set("what", c.what);
    b.set("how", c.how);
    if (c.page >= 0) b.set("page", c.page + 1);
    else b.setNull("page");
    b.set("name", c.name);
    return b.get();
}

Value signatureValue(const OpenedRef& o, const edit::Signature& s) {
    ObjectBuilder b;
    b.set("field", s.field);
    b.set("kind", s.kind);
    b.set("intact", s.intact);
    b.set("wholeFile", s.wholeFile);
    b.set("signer", s.signer);
    b.set("issuer", s.issuer);
    b.set("serial", s.serial);
    b.set("validFrom", s.validFrom);
    b.set("validTo", s.validTo);
    b.set("name", s.name);
    b.set("reason", s.reason);
    b.set("location", s.location);
    b.set("contact", s.contact);
    b.set("date", s.date);
    b.set("signedAt", s.signedAt);
    b.set("digest", s.digest);
    b.set("coveredBytes", s.covered);
    b.set("problem", s.problem);
    if (s.allows) b.set("allows", std::string(s.allows == 1 ? "nothing" : s.allows == 2 ? "fill" : "annotate"));
    if (s.stampedAt.empty()) b.setNull("timestamp");
    else {
        ObjectBuilder t;
        t.set("time", s.stampedAt);
        t.set("authority", s.stampedBy);
        t.set("intact", s.stampIntact);
        b.set("timestamp", t.get());
    }
    const auto end = static_cast<size_t>(s.covered);
    const bool whole = s.wholeFile || !end;
    b.accessor("changes", [o, end, whole](Value, std::span<const Value>) -> Value {
        rd::Document& doc = begin(o);
        const std::vector<edit::Change> all = whole ? std::vector<edit::Change>() : edit::changesSince(doc, end);
        return hostArrayOf(all.size(), [&](size_t i) { return changeValue(all[i]); });
    });
    b.def("document", 0, [o, end](Value, std::span<const Value>) -> Value {
        auto made = std::make_shared<Opened>();
        if (end) made->doc = begin(o).before(end);
        if (!made->doc) ev::throwError("signature.document: what it is over is no document");
        return documentValue(made);
    });
    return b.get();
}

} // namespace

// ---- What a document and a page can do -------------------------------------------

void defineEditing(ObjectBuilder& b, const OpenedRef& o) {
    b.accessor("signatures", [o](Value, std::span<const Value>) -> Value {
        rd::Document& doc = begin(o);
        const std::vector<edit::Signature> all = edit::signatures(doc);
        return hostArrayOf(all.size(), [&](size_t i) { return signatureValue(o, all[i]); });
    });
    b.def("sign", 1, [o](Value, std::span<const Value> a) -> Value { return signPdf(o, argAt(a, 0)); });
    b.def("fill", 1, [o](Value, std::span<const Value> a) -> Value { return fillForm(o, argAt(a, 0)); });
    b.def("setInfo", 1, [o](Value, std::span<const Value> a) -> Value {
        if (!ev::isObject(argAt(a, 0))) ev::throwTypeError("setInfo: an object of entries is needed");
        std::vector<std::pair<std::string, std::string>> all;
        for (const std::string& key : officeKeys(a[0])) {
            if (key == "CreationDate" || key == "ModDate") ev::throwTypeError("setInfo: the dates are the file's own");
            all.emplace_back(key, textOption(a[0], key.c_str(), ""));
        }
        rd::Document& doc = begin(o);
        attempt("setInfo", [&] { edit::setInformation(doc, all); });
        return ev::undefined();
    });
    b.def("arrange", 1, [o](Value, std::span<const Value> a) -> Value {
        if (!ev::isArray(argAt(a, 0))) ev::throwTypeError("arrange: a list of page numbers is needed");
        const std::vector<int> pages = pageList(a[0], begin(o).pages().size());
        rd::Document& doc = begin(o);
        attempt("arrange", [&] { edit::arrange(doc, pages); });
        o->changed();
        return ev::undefined();
    });
    b.def("addPage", 1, [o](Value, std::span<const Value> a) -> Value {
        const Value opts = argAt(a, 0);
        const int at = placeOption(opts, begin(o).pages().size());
        double width = 612, height = 792;
        if (const auto& pages = begin(o).pages(); !pages.empty()) {   // like the one before it
            const rd::Page& near = pages[static_cast<size_t>(std::max(at - 1, 0))];
            width = near.width();
            height = near.height();
        }
        width = option(opts, "width", width);
        height = option(opts, "height", height);
        if (!(width >= 3 && width <= 14400 && height >= 3 && height <= 14400)) ev::throwRangeError("addPage: a page is 3 to 14400 points either way");
        rd::Document& doc = begin(o);
        attempt("addPage", [&] { edit::insertBlank(doc, at, width, height); });
        o->changed();
        return pageValue(o, at);
    });
    b.def("append", 2, [o](Value, std::span<const Value> a) -> Value { return append(o, argAt(a, 0), argAt(a, 1)); });
    b.def("extract", 1, [o](Value, std::span<const Value> a) -> Value { return extract(o, argAt(a, 0)); });
    b.def("mark", 0, [o](Value, std::span<const Value>) -> Value {
        rd::Document& doc = begin(o);
        o->marks.push_back({doc.state(), o->redacted});
        return ev::fromDouble(static_cast<double>(o->marks.size()));
    });
    b.def("rewind", 1, [o](Value, std::span<const Value> a) -> Value {
        const double n = hasArg(a, 0) ? numAt(a, 0) : 0;
        rd::Document& doc = begin(o);
        if (!(n >= 1 && n <= static_cast<double>(o->marks.size()))) ev::throwRangeError("rewind: a number that mark() gave is needed");
        const Opened::Mark& m = o->marks[static_cast<size_t>(n) - 1];
        doc.rewind(m.state);
        o->redacted = m.redacted;
        o->changed();
        return ev::undefined();
    });
    b.def("save", 1, [o](Value, std::span<const Value> a) -> Value { return save(o, argAt(a, 0)); });
}

void definePageEditing(ObjectBuilder& b, const PageRef& p) {
    b.def("annotations", 0, [p](Value, std::span<const Value>) -> Value {
        const int at = placeOf(p);
        const std::vector<edit::Annotation> all = attempt("page.annotations", [&] { return edit::annotations(*p.o->doc, at); });
        return hostArrayOf(all.size(), [&](size_t i) { return annotationValue(all[i]); });
    });
    b.def("annotate", 1, [p](Value, std::span<const Value> a) -> Value { return annotate(p, argAt(a, 0)); });
    b.def("removeAnnotation", 1, [p](Value, std::span<const Value> a) -> Value {
        const int id = i32At(a, 0), at = placeOf(p);
        attempt("page.removeAnnotation", [&] { edit::removeAnnotation(*p.o->doc, at, id); });
        p.o->changed();
        return ev::undefined();
    });
    b.def("redact", 2, [p](Value, std::span<const Value> a) -> Value {
        std::vector<gfx::Rect> boxes;
        boxesOf(argAt(a, 0), boxes);
        std::optional<gfx::Color> cover = gfx::Color{0, 0, 0, 1};
        if (ev::isObject(argAt(a, 1))) cover = colourOption(a[1], "color", cover);
        const int at = placeOf(p);
        const edit::Removed gone = attempt("page.redact", [&] { return edit::redact(*p.o->doc, at, boxes, cover); });
        p.o->changed();
        p.o->redacted = true;
        ObjectBuilder r;
        r.set("characters", gone.characters);
        r.set("pictures", gone.pictures);
        r.set("shapes", gone.shapes);
        r.set("annotations", gone.annotations);
        return r.get();
    });
    b.def("rotate", 1, [p](Value, std::span<const Value> a) -> Value {
        const double by = hasArg(a, 0) ? numAt(a, 0) : 90;
        if (!(std::fabs(by) <= 1e6) || std::fmod(by, 90) != 0) ev::throwRangeError("page.rotate: a page is turned by 90, 180 or 270 degrees");
        const int at = placeOf(p);
        attempt("page.rotate", [&] { edit::rotate(*p.o->doc, at, static_cast<int>(by)); });
        p.o->changed();
        return ev::undefined();
    });
    b.def("crop", 1, [p](Value, std::span<const Value> a) -> Value {
        std::optional<gfx::Rect> box;
        if (given(argAt(a, 0))) box = boxOf(a[0]);
        const int at = placeOf(p);
        attempt("page.crop", [&] { edit::crop(*p.o->doc, at, box); });
        p.o->changed();
        return ev::undefined();
    });
}

Value createPdf(Value, std::span<const Value>) {
    auto o = std::make_shared<Opened>();
    o->doc = attempt("bro.pdf.create", [] { return edit::blank(); });
    return documentValue(o);
}

Value createIdentity(Value, std::span<const Value> a) {
    const Value opts = argAt(a, 0);
    if (!ev::isObject(opts)) ev::throwTypeError("bro.pdf.createIdentity: a name and a password are needed");
    edit::IdentityOptions o;
    o.name = textOption(opts, "name", "");
    o.organization = textOption(opts, "organization", "");
    o.email = textOption(opts, "email", "");
    o.password = textOption(opts, "password", "");
    o.days = static_cast<int>(std::clamp(option(opts, "days", o.days), 1.0, 36500.0));
    return officeUint8(attempt("bro.pdf.createIdentity", [&] { return edit::createIdentity(o); }));
}

} // namespace bro::bronze_host::pdfjs
