// `bro.pdf.print` and `window.print` (docs/pdf-api.js), over pdf/write/print.h.

#include "bronze_host/bronze_host.h"
#include "bronze_host/host_access.h"
#include "bronze_host/host_bro_namespaces.h"
#include "bronze_host/host_builder.h"
#include "bronze_host/host_element.h"
#include "bronze_host/host_page_options.h"
#include "bronze_host/host_printing.h"
#include "bronze_host/host_runtime.h"
#include "bronze_host/host_values.h"
#include "dom/document.h"
#include "dom/element.h"
#include "engine/engine.h"
#include "engine/iframe.h"
#include "engine/view_transitions.h"
#include "layout/draw_traversal.h"
#include "layout/el_remote_view.h"
#include "pdf/write/print.h"
#include "platform/dialogs.h"
#include "render/layer_source.h"
#include "util/asset_path.h"
#include "util/log.h"

#include <array>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <memory>
#include <optional>
#include <sstream>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace bro::bronze_host {

namespace {

namespace writer = pdf::write;

// The picture of an element that is a layer of its own.
gfx::ImageRef layerPicture(engine::Engine& engine, dom::Element* el) {
    layout::DrawTraversal::LayerBreak lb;
    lb.element = el;
    lb.localW = el->layoutBox().contentRect.width;
    lb.localH = el->layoutBox().contentRect.height;
    if (!(lb.localW > 0 && lb.localH > 0)) return nullptr;
    if (el->sceneGraph()) lb.source = render::SceneLayerSource{el->nodeId()};
    else if (el->webglContext()) lb.source = render::WebGLLayerSource{el->nodeId()};
    else if (el->kernelCanvas()) lb.source = render::KernelCanvasLayerSource{el->nodeId()};
    else if (el->webgpuContext()) lb.source = render::WebGPULayerSource{el->nodeId()};
    else if (auto* view = el->remoteViewControl()) lb.source = render::RemoteViewLayerSource{view->viewId()};
    else return nullptr;
    return engine.viewTransitions().stillOf(lb);
}

bool make(dom::Document& doc, dom::Element* only, const writer::PrintOptions& options, std::string& out, std::string& error) {
    engine::Engine* engine = hostEngine();
    if (!engine || !engine->textMetrics() || !engine->renderer()) {
        error = "nothing is drawn here";
        return false;
    }
    engine->flushLayoutForRead(&doc);
    engine->renderPendingScenes(true);
    engine->redrawSkippedScenes();
    writer::PrintHost host;
    host.metrics = engine->textMetrics();
    host.renderer = engine->renderer();
    host.hovered = engine->hoveredElement();
    host.layerPicture = [engine](dom::Element* el) { return layerPicture(*engine, el); };
    host.frameDocument = [engine](dom::Element* el) -> dom::Document* {
        engine::IframeDoc* frame = engine->iframes().forElement(el);
        return frame ? frame->document.get() : nullptr;
    };
    return writer::print(doc, only, options, host, out, error);
}

bool save(const std::string& path, const std::string& bytes) {
    std::ofstream f(std::filesystem::path(std::u8string(path.begin(), path.end())), std::ios::binary | std::ios::trunc);
    f.write(bytes.data(), std::streamsize(bytes.size()));
    f.close();
    return bool(f);
}

// ---- Options ------------------------------------------------------------------

constexpr const char* kPrint = "bro.pdf.print";

[[noreturn]] void refuse(const std::string& what, const char* who = kPrint) { ev::throwTypeError(std::string(who) + ": " + what); }

bool given(Value v) { return !v.isUndefined() && !v.isNull(); }

float lengthOf(Value v, const char* what, const char* who) {
    float px = NAN;
    if (v.isNumber()) px = float(v.asNumber());
    else if (ev::isString(v) && !writer::lengthPx(ev::toUtf8(v), 0, 16, px)) px = NAN;
    if (!std::isfinite(px) || px < 0 || px > 20000) refuse(std::string(what) + " is not a length", who);
    return px;
}

std::vector<std::string> wordsOf(const std::string& text) {
    std::istringstream in(text);
    std::vector<std::string> out;
    for (std::string w; in >> w;) out.push_back(w);
    return out;
}

void readSize(Value v, writer::PageDefaults& page, const char* who) {
    page.forceSize = true;
    if (ev::isObject(v)) {
        ev::Persistent size(v);
        page.width = lengthOf(ev::getProperty(size.get(), "width"), "size.width", who);
        page.height = lengthOf(ev::getProperty(size.get(), "height"), "size.height", who);
    } else {
        std::vector<float> lengths;
        bool named = false, landscape = false;
        for (std::string w : wordsOf(ev::isString(v) ? ev::toUtf8(v) : std::string())) {
            for (char& c : w)
                if (c >= 'A' && c <= 'Z') c = char(c + 32);
            float px = 0;
            if (w == "landscape") landscape = true;
            else if (w == "portrait") landscape = false;
            else if (writer::paperSize(w, page.width, page.height)) named = true;
            else if (writer::lengthPx(w, 0, 16, px)) lengths.push_back(px);
            else refuse("no paper size \"" + w + "\"", who);
        }
        if (!lengths.empty()) {
            page.width = lengths[0];
            page.height = lengths.size() > 1 ? lengths[1] : lengths[0];
        } else if (!named && !landscape) {
            refuse("size is a paper's name, or two lengths", who);
        }
        if (landscape && page.width < page.height) std::swap(page.width, page.height);
    }
    if (page.width < 48 || page.height < 48) refuse("the page is too small", who);
}

void readMargins(Value v, std::array<float, 4>& margins, const char* who) {
    std::vector<float> m;
    if (hostIsArray(v)) {
        ev::Persistent list(v);
        const double n = ev::toDouble(ev::getProperty(list.get(), "length"));
        for (uint32_t i = 0; i < 4 && i < n; ++i) m.push_back(lengthOf(ev::getElement(list.get(), i), "margins", who));
    } else if (ev::isObject(v)) {
        ev::Persistent sides(v);
        for (const char* side : {"top", "right", "bottom", "left"}) {
            const Value s = ev::getProperty(sides.get(), side);
            m.push_back(ev::isUndefined(s) ? 0.0f : lengthOf(s, "margins", who));
        }
    } else if (ev::isString(v)) {
        for (const std::string& w : wordsOf(ev::toUtf8(v))) {
            float px = 0;
            if (!writer::lengthPx(w, 0, 16, px) || px < 0) refuse("margins are lengths", who);
            m.push_back(px);
        }
    } else {
        m.push_back(lengthOf(v, "margins", who));
    }
    if (m.empty() || m.size() > 4) refuse("margins are one to four lengths", who);
    // As CSS has them: top, right, bottom, left.
    margins = {m[0], m.size() > 1 ? m[1] : m[0], m.size() > 2 ? m[2] : m[0],
               m.size() > 3 ? m[3] : m.size() > 1 ? m[1] : m[0]};
}

std::string pdfDate(Value v) {
    double ms = NAN;
    if (v.isNumber()) {
        ms = v.asNumber();
    } else if (ev::isObject(v)) {
        ev::Persistent date(v);
        ev::Persistent get(ev::getProperty(date.get(), "getTime"));
        if (ev::isFunction(get.get())) {
            const ev::CallResult r = ev::call(get.get(), date.get(), {});
            if (!r.thrown && r.value.isNumber()) ms = r.value.asNumber();
        }
    }
    if (!std::isfinite(ms) || std::abs(ms) > 2.0e14) refuse("date is not a Date");
    const std::chrono::sys_seconds at{std::chrono::seconds(int64_t(std::floor(ms / 1000)))};
    const auto day = std::chrono::floor<std::chrono::days>(at);
    const std::chrono::year_month_day ymd{day};
    const std::chrono::hh_mm_ss<std::chrono::seconds> time{at - day};
    char text[64];
    std::snprintf(text, sizeof(text), "D:%04d%02u%02u%02d%02d%02dZ", int(ymd.year()), unsigned(ymd.month()), unsigned(ymd.day()),
                  int(time.hours().count()), int(time.minutes().count()), int(time.seconds().count()));
    return text;
}

writer::PrintOptions standard() {
    writer::PrintOptions o;
    readPageOptions(ev::undefined(), o.page, kPrint);
    return o;
}

writer::PrintOptions readOptions(Value v, std::string& path) {
    writer::PrintOptions o = standard();
    if (!ev::isObject(v)) return o;
    ev::Persistent from(v);
    const auto get = [&](const char* name) { return ev::getProperty(from.get(), name); };
    readPageOptions(from.get(), o.page, kPrint);
    if (const Value x = get("dpi"); given(x)) {
        if (!x.isNumber() || !(x.asNumber() >= 36 && x.asNumber() <= 1200)) refuse("dpi is a number from 36 to 1200");
        o.dpi = float(x.asNumber());
    }
    if (const Value x = get("links"); given(x)) o.links = ev::toBool(x);
    if (const Value x = get("bookmarks"); given(x)) o.outline = ev::toBool(x);
    if (const Value x = get("tagged"); given(x)) o.tagged = ev::toBool(x);
    if (const Value x = get("forms"); given(x)) o.forms = ev::toBool(x);
    if (const Value x = get("archive"); given(x)) o.archive = ev::toBool(x);
    const auto text = [&](const char* name, std::string& to) {
        const Value x = get(name);
        if (!given(x)) return;
        if (!ev::isString(x)) refuse(std::string(name) + " is a string");
        to = ev::toUtf8(x);
    };
    text("title", o.title);
    text("author", o.author);
    text("subject", o.subject);
    text("keywords", o.keywords);
    text("creator", o.creator);
    text("language", o.language);
    text("path", path);
    if (const Value x = get("date"); given(x)) o.created = pdfDate(x);
    return o;
}

// The document printed, and the element of it when it is not all of it.
dom::Document* readTarget(Value v, dom::Element*& only) {
    only = nullptr;
    if (v.isUndefined() || v.isNull()) return currentHostDocument();
    dom::Element* el = hostElementOf(v);
    if (!el && ev::isObject(v)) {   // a document
        ev::Persistent target(v);
        el = hostElementOf(ev::getProperty(target.get(), "documentElement"));
    }
    if (!el || !el->document()) refuse("the target is an element or a document");
    dom::Document* doc = el->document();
    const dom::Element* top = el;
    while (const dom::Element* up = top->layoutParent()) top = up;
    if (top != doc->documentElement()) refuse("the element is not in a document");
    if (el != doc->documentElement() && el != doc->body()) only = el;
    return doc;
}

// ---- The functions ------------------------------------------------------------

Value printFn(Value, std::span<const Value> args) {
    std::string path;
    const writer::PrintOptions options = readOptions(argAt(args, 1), path);
    if (!path.empty()) {
        path = util::resolveAssetWritePath(path);
        requirePathAccess(path, /*write=*/true);
    }
    dom::Element* only = nullptr;
    dom::Document* doc = readTarget(argAt(args, 0), only);
    if (!doc) refuse("there is no document");
    std::string bytes, error;
    if (!make(*doc, only, options, bytes, error)) ev::throwError("bro.pdf.print: " + error);
    if (path.empty()) return makeUint8Array(reinterpret_cast<const uint8_t*>(bytes.data()), bytes.size());
    if (!save(path, bytes)) ev::throwError("bro.pdf.print: cannot write " + path);
    return ev::fromUtf8(path);
}

// `beforeprint` and `afterprint`, on the window.
void tellPage(const char* type) {
    const ev::GlobalValue window = ev::globalValue("globalThis"), event = ev::globalValue("Event");
    if (!window.found || !event.found || !ev::isFunction(event.value)) return;
    ev::Persistent target(window.value), ctor(event.value);
    ev::Persistent dispatch(ev::getProperty(target.get(), "dispatchEvent"));
    if (!ev::isFunction(dispatch.get())) return;
    const Value name = ev::fromUtf8(type);
    const ev::CallResult made = ev::construct(ctor.get(), std::span<const Value>(&name, 1));
    if (made.thrown) return;
    const Value arg = made.value;
    const ev::CallResult r = ev::call(dispatch.get(), target.get(), std::span<const Value>(&arg, 1));
    if (r.thrown) reportBronzeError(type, r.value);
}

std::string fileNameOf(const std::string& title) {
    std::string out;
    for (const char c : title) {
        const bool barred = static_cast<unsigned char>(c) < 0x20 || std::string_view("<>:\"/\\|?*").find(c) != std::string_view::npos;
        out += barred ? ' ' : c;
    }
    while (!out.empty() && (out.back() == ' ' || out.back() == '.')) out.pop_back();
    const size_t from = out.find_first_not_of(' ');
    return (from == std::string::npos ? std::string("page") : out.substr(from)) + ".pdf";
}

// The page as it is now, to the printer the system's dialog says, or where
// there is none, to a file.
Value windowPrintFn(Value, std::span<const Value>) {
    dom::Document* doc = currentHostDocument();
    if (!doc) return ev::undefined();
    tellPage("beforeprint");
    auto bytes = std::make_shared<std::string>();
    std::string error;
    const bool ok = make(*doc, nullptr, standard(), *bytes, error);
    const std::string name = fileNameOf(doc->title());
    tellPage("afterprint");
    if (!ok) {
        LOG_ERROR("window.print: %s", error.c_str());
        return ev::undefined();
    }
    if (printPdf(*bytes, doc->title().empty() ? std::string("bro") : doc->title())) return ev::undefined();
    platform::Dialogs::saveFileDialogAsync("PDF|pdf", name, [bytes](bool answered, std::vector<std::string> picked, std::string refusal) {
        if (!answered) {
            LOG_ERROR("window.print: %s", refusal.c_str());
        } else if (!picked.empty() && !save(picked[0], *bytes)) {
            LOG_ERROR("window.print: cannot write %s", picked[0].c_str());
        }
    });
    return ev::undefined();
}

}  // namespace

void readPageOptions(Value options, writer::PageDefaults& page, const char* who) {
    page = {};
    page.width = 816;   // Letter
    page.height = 1056;
    page.margins = {48, 48, 48, 48};
    if (!ev::isObject(options)) return;
    const ev::Persistent from(options);
    if (const Value x = ev::getProperty(from.get(), "size"); given(x)) readSize(x, page, who);
    if (const Value x = ev::getProperty(from.get(), "landscape"); given(x) && ev::toBool(x)) {
        page.landscape = true;
        if (page.width < page.height) std::swap(page.width, page.height);
    }
    if (const Value x = ev::getProperty(from.get(), "margins"); given(x)) {
        readMargins(x, page.margins, who);
        page.forceMargins = true;
    }
}

bool printDocument(dom::Document& doc, const pdf::write::PrintOptions& options, std::string& bytes, std::string& error) {
    tellPage("beforeprint");
    const bool ok = make(doc, nullptr, options, bytes, error);
    tellPage("afterprint");
    return ok;
}

void installPdfPrintApi(Value broRoot) {
    ev::Persistent root(broRoot);
    ev::Persistent ns(ev::getProperty(root.get(), "pdf"));
    if (!ev::isObject(ns.get())) {
        ns.set(ev::createObject());
        ev::setProperty(root.get(), "pdf", ns.get());
    }
    ev::Persistent print(ev::makeFunction(&printFn, 2, "print"));
    ev::setProperty(ns.get(), "print", print.get());
    ev::registerGlobal("print", ev::makeFunction(&windowPrintFn, 0, "print"));
}

}  // namespace bro::bronze_host
