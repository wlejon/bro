// `__bro_office`: what js/office_*.js read and write files through. XML and HTML
// come out as one shape of tree, `{ name, attrs, children }`, whose children are
// elements and strings.

#include "bronze_host/native_office.h"
#include "bronze_host/host_access.h"
#include "office/archive.h"
#include "office/xml.h"

#include "html/parser.h"

#include <broimage/decode.h>

#include <cstring>
#include <string_view>

extern "C" void bro_office_package_main();
extern "C" void bro_office_sheet_main();
extern "C" void bro_office_sheet_parts_main();
extern "C" void bro_office_math_main();
extern "C" void bro_office_doc_main();
extern "C" void bro_office_doc_more_main();
extern "C" void bro_office_doc_read_main();
extern "C" void bro_office_doc_keep_main();
extern "C" void bro_office_slides_main();
extern "C" void bro_office_slides_keep_main();
extern "C" void bro_office_slides_motion_main();
extern "C" void bro_office_slides_chart_main();
extern "C" void bro_office_sheet_rules_main();
extern "C" void bro_office_sheet_charts_main();
extern "C" void bro_office_sheet_pivot_main();
extern "C" void bro_office_sheet_edit_main();
extern "C" void bro_office_sheet_shown_main();
extern "C" void bro_office_formats_main();
extern "C" void bro_office_compound_main();
extern "C" void bro_office_odf_main();
extern "C" void bro_office_odf_chart_main();
extern "C" void bro_office_ods_rules_main();
extern "C" void bro_office_ods_main();
extern "C" void bro_office_xls_main();
extern "C" void bro_office_markdown_main();
extern "C" void bro_office_odt_main();
extern "C" void bro_office_rtf_main();
extern "C" void bro_office_epub_main();
extern "C" void bro_office_doc_binary_main();
extern "C" void bro_office_mail_main();
extern "C" void bro_office_odp_main();
extern "C" void bro_office_ppt_main();
extern "C" void bro_calendar_main();

namespace bro::bronze_host {

using namespace bro::office;

namespace {

constexpr size_t kMaxTreeDepth = 256;

// Elements by the prefixes the modules know (office/xml.h, xmlKnownPrefix),
// whichever ones the document chose.
class TreeBuilder {
public:
    // `places`: each element also has `from` and `to`, where it is in the text,
    // and `ns`, declarations it needs that stand between the root and it.
    TreeBuilder(std::string_view xml, bool places) : x_(xml), places_(places) {}

    Value build() {
        if (x_.next() != XmlReader::Event::Start) fail();
        const Value root = element();
        if (x_.next() != XmlReader::Event::Eof) fail();
        return root;
    }

private:
    struct Prefix {
        std::string_view name;
        const char* known;  // null: the document's own stays
        std::string uri;
    };

    void declare(std::string_view prefix, std::string_view raw) {
        std::string uri = xmlDecode(raw, true);
        const char* const known = xmlKnownPrefix(uri);
        scope_.push_back({prefix, known, std::move(uri)});
    }

    // The declarations in force before scope_[had] and after the root's that the
    // element does not make itself.
    std::string inherited(size_t had) const {
        std::string out;
        for (size_t i = rootScope_; i < had; ++i) {
            bool hidden = false;
            for (size_t k = i + 1; k < scope_.size() && !hidden; ++k) hidden = scope_[k].name == scope_[i].name;
            if (hidden) continue;
            out += scope_[i].name.empty() ? " xmlns" : " xmlns:" + std::string(scope_[i].name);
            out += "=\"";
            xmlEscape(out, scope_[i].uri);
            out += '"';
        }
        return out;
    }

    [[noreturn]] void fail() {
        ev::throwError("the XML is damaged: " + (x_.error().empty() ? std::string("there is no element") : x_.error()));
    }

    std::string known(std::string_view name, bool attribute) const {
        const size_t colon = name.find(':');
        const std::string_view prefix = colon == std::string_view::npos ? std::string_view() : name.substr(0, colon);
        if (attribute && prefix.empty()) return std::string(name);
        for (size_t i = scope_.size(); i-- > 0;) {
            if (scope_[i].name != prefix) continue;
            if (!scope_[i].known) break;
            const std::string local(xmlLocal(name));
            return *scope_[i].known ? std::string(scope_[i].known) + ":" + local : local;
        }
        return std::string(name);
    }

    Value element() {
        if (x_.depth() > kMaxTreeDepth) ev::throwError("the XML is nested too deeply");
        const size_t had = scope_.size(), from = x_.from();
        const bool root = x_.depth() <= 1;
        for (const XmlAttr& a : x_.attrs()) {
            if (a.name == "xmlns") declare({}, a.raw);
            else if (a.name.starts_with("xmlns:")) declare(a.name.substr(6), a.raw);
        }
        if (root) rootScope_ = scope_.size();
        const std::string ns = places_ && !root ? inherited(had) : std::string();
        Value node = ev::createObject();
        node = ev::setProperty(node, "name", ev::fromUtf8(known(x_.name(), false)));
        Value attrs = ev::createObject();
        for (const XmlAttr& a : x_.attrs())
            if (!a.name.starts_with("xmlns") && a.name != "__proto__")
                attrs = ev::setProperty(attrs, known(a.name, true), ev::fromUtf8(xmlDecode(a.raw, true)));
        node = ev::setProperty(node, "attrs", attrs);
        Value children = ev::makeArray(0);
        uint32_t n = 0;
        std::string text;
        const auto flush = [&] {
            if (text.empty()) return;
            children = ev::setElement(children, n++, ev::fromUtf8(text));
            text.clear();
        };
        for (bool open = true; open;) {
            switch (x_.next()) {
                case XmlReader::Event::Text: x_.appendText(text); break;
                case XmlReader::Event::Start: {
                    flush();
                    const Value child = element();
                    children = ev::setElement(children, n++, child);
                    break;
                }
                case XmlReader::Event::End: open = false; break;
                default: fail();
            }
        }
        flush();
        scope_.erase(scope_.begin() + static_cast<std::ptrdiff_t>(had), scope_.end());
        if (places_) {
            node = ev::setProperty(node, "from", ev::fromDouble(static_cast<double>(from)));
            node = ev::setProperty(node, "to", ev::fromDouble(static_cast<double>(x_.to())));
            if (!ns.empty()) node = ev::setProperty(node, "ns", ev::fromUtf8(ns));
        }
        return ev::setProperty(node, "children", children);
    }

    size_t rootScope_ = 0;
    XmlReader x_;
    bool places_;
    std::vector<Prefix> scope_;
};

Value htmlNode(const htmlayout::html::Node& from, size_t depth) {
    namespace html = htmlayout::html;
    Value node = ev::createObject();
    node = ev::setProperty(node, "name", ev::fromUtf8(from.type == html::NodeType::Element ? from.name : "#root"));
    Value attrs = ev::createObject();
    for (const html::Attribute& a : from.attrs)
        if (a.name != "__proto__") attrs = ev::setProperty(attrs, a.name, ev::fromUtf8(a.value));
    node = ev::setProperty(node, "attrs", attrs);
    Value children = ev::makeArray(0);
    uint32_t n = 0;
    for (const html::Node* c = from.firstChild; c && depth < kMaxTreeDepth; c = c->next) {
        if (c->type == html::NodeType::Text) {
            children = ev::setElement(children, n++, ev::fromUtf8(c->text));
        } else if (c->type == html::NodeType::Element) {
            const Value child = htmlNode(*c, depth + 1);
            children = ev::setElement(children, n++, child);
        }
    }
    return ev::setProperty(node, "children", children);
}

Value parseXml(Value, std::span<const Value> a) {
    std::vector<uint8_t> bytes;
    if (!officeBytes(argAt(a, 0), bytes)) return ev::throwTypeError("parseXml: a string or bytes are needed");
    const std::string text = xmlText(std::move(bytes));
    if (!boolAt(a, 1)) return TreeBuilder(text, false).build();
    // With places, the root also has the UTF-8 text they are in.
    const Value root = TreeBuilder(text, true).build();
    return ev::setProperty(root, "bytes", officeUint8(text));
}

Value parseHtml(Value, std::span<const Value> a) {
    const Value v = argAt(a, 0);
    if (!ev::isString(v)) return ev::throwTypeError("HTML is given as a string");
    const std::string text = ev::toUtf8(v);
    const htmlayout::html::Tree tree = htmlayout::html::parse(text);
    return htmlNode(*tree.root, 0);
}

Value escapeXml(Value, std::span<const Value> a) {
    const Value v = argAt(a, 0);
    if (ev::isObject(v)) return ev::throwTypeError("a string is needed, not an object");
    const std::string text = ev::toUtf8(v);
    std::string out;
    out.reserve(text.size() + 16);
    xmlEscape(out, text);
    return ev::fromUtf8(out);
}

// { width, height, type } of a picture Office shows; `type` is its extension.
Value imageInfo(Value, std::span<const Value> a) {
    std::vector<uint8_t> b;
    if (ev::isString(argAt(a, 0)) || !officeBytes(argAt(a, 0), b)) return ev::null();
    const auto starts = [&](std::string_view magic) {
        return b.size() >= magic.size() && std::memcmp(b.data(), magic.data(), magic.size()) == 0;
    };
    const char* type = starts("\x89PNG") ? "png"
                       : starts("\xFF\xD8\xFF") ? "jpeg"
                       : starts("GIF8") ? "gif"
                       : starts("BM") ? "bmp"
                       : starts(std::string_view("II*\0", 4)) || starts(std::string_view("MM\0*", 4)) ? "tiff"
                                                                                                         : nullptr;
    int w = 0, h = 0, channels = 0;
    if (!type || !broimage::probe_dimensions_memory(b.data(), b.size(), &w, &h, &channels) || w <= 0 || h <= 0)
        return ev::null();
    ObjectBuilder out;
    out.set("width", int32_t{w});
    out.set("height", int32_t{h});
    out.set("type", type);
    return out.get();
}

Value readFile(Value, std::span<const Value> a) {
    const std::string path = officeReadPath(argAt(a, 0), "open");
    std::string err;
    const auto source = fileSource(path, err);
    if (!source) return ev::throwError(err);
    if (source->size() > ev::kMaxArrayBufferBytes) return ev::throwRangeError("'" + path + "' is too large");
    std::vector<uint8_t> bytes(static_cast<size_t>(source->size()));
    if (!bytes.empty() && !source->read(0, bytes.data(), bytes.size())) return ev::throwError("'" + path + "' cannot be read");
    return officeUint8(bytes);
}

Value writeFile(Value, std::span<const Value> a) {
    const std::string path = officeWritePath(argAt(a, 0), "save");
    std::vector<uint8_t> bytes;
    if (!officeBytes(argAt(a, 1), bytes)) return ev::throwTypeError("save: bytes are needed");
    std::string err;
    const auto sink = fileSink(path, err);
    if (!sink) return ev::throwError(err);
    if (!sink->write(bytes.data(), bytes.size()) || !sink->close()) return ev::throwError("'" + path + "' cannot be written");
    return ev::fromDouble(static_cast<double>(bytes.size()));
}

// The object the modules share, made on the first one's install in a realm.
bool haveOffice(const char* member) {
    const ev::GlobalValue g = ev::globalValue("globalThis");
    if (!g.found) return false;
    const Value office = ev::getProperty(g.value, "__bro_office");
    return ev::isObject(office) && (!member || !ev::isUndefined(ev::getProperty(office, member)));
}

void installPackageModule() {
    installOfficeHooks();
    if (!haveOffice("Package")) ev::runEntry(bro_office_package_main);
}

// What the formats beside Office's own are read and written with.
void installFormatModules() {
    if (haveOffice("Odf")) return;
    ev::runEntry(bro_office_formats_main);
    ev::runEntry(bro_office_compound_main);
    ev::runEntry(bro_office_odf_main);
    ev::runEntry(bro_office_odf_chart_main);
}

}  // namespace

void installOfficeHooks() {
    if (haveOffice(nullptr)) return;
    ObjectBuilder office;
    office.def("parseXml", 2, parseXml);
    office.def("parseHtml", 1, parseHtml);
    office.def("escape", 1, escapeXml);
    office.def("imageInfo", 1, imageInfo);
    office.def("readFile", 1, readFile);
    office.def("writeFile", 2, writeFile);
    installSheetBook(office);
    ev::setProperty(ev::globalValue("globalThis").value, "__bro_office", office.get());
}

void installSheetModule() {
    installPackageModule();
    ev::runEntry(bro_office_sheet_parts_main);
    ev::runEntry(bro_office_sheet_main);
    ev::runEntry(bro_office_sheet_rules_main);
    ev::runEntry(bro_office_sheet_charts_main);
    ev::runEntry(bro_office_sheet_pivot_main);
    ev::runEntry(bro_office_sheet_edit_main);
    ev::runEntry(bro_office_sheet_shown_main);
    installFormatModules();
    ev::runEntry(bro_office_ods_rules_main);
    ev::runEntry(bro_office_ods_main);
    ev::runEntry(bro_office_xls_main);  // has the formats opened: the last
}

void installDocModule() {
    installPackageModule();
    ev::runEntry(bro_office_math_main);
    ev::runEntry(bro_office_doc_main);
    ev::runEntry(bro_office_doc_more_main);
    ev::runEntry(bro_office_doc_read_main);
    ev::runEntry(bro_office_doc_keep_main);
    installFormatModules();
    ev::runEntry(bro_office_markdown_main);
    ev::runEntry(bro_office_odt_main);
    ev::runEntry(bro_office_rtf_main);
    ev::runEntry(bro_office_epub_main);
    ev::runEntry(bro_office_doc_binary_main);
    ev::runEntry(bro_office_mail_main);  // has the formats opened: the last
}

void installSlidesModule() {
    installPackageModule();
    ev::runEntry(bro_office_slides_main);
    ev::runEntry(bro_office_slides_keep_main);
    ev::runEntry(bro_office_slides_motion_main);
    ev::runEntry(bro_office_slides_chart_main);
    installFormatModules();
    ev::runEntry(bro_office_odp_main);
    ev::runEntry(bro_office_ppt_main);  // has the formats opened: the last
}

void installCalendarModule() {
    installOfficeHooks();  // its files
    ev::runEntry(bro_calendar_main);
}

}  // namespace bro::bronze_host
