#include "dom/embedded_content.h"

#include "dom/element.h"

#include <algorithm>
#include <initializer_list>

namespace bro::dom {

namespace {

std::string lower(std::string_view s) {
    std::string out(s);
    for (char& c : out)
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c + 32);
    return out;
}

// The path's extension with its dot, in lower case; "" for none.
std::string extensionOf(std::string_view path) {
    const size_t slash = path.find_last_of("/\\");
    const std::string_view file = slash == std::string_view::npos ? path : path.substr(slash + 1);
    const size_t dot = file.rfind('.');
    return dot == std::string_view::npos ? std::string() : lower(file.substr(dot));
}

bool among(std::string_view what, std::initializer_list<std::string_view> list) {
    return std::find(list.begin(), list.end(), what) != list.end();
}

// A type one of these may be given that bro shows.
bool isShownType(std::string_view type) {
    return type.substr(0, 6) == "image/" ||
           among(type, {"text/html", "application/xhtml+xml", "text/xml", "application/xml", "application/pdf"});
}

}  // namespace

bool isEmbedTag(std::string_view tag) {
    return tag == "embed" || tag == "EMBED" || tag == "object" || tag == "OBJECT";
}

bool isImagePath(std::string_view path) {
    return among(extensionOf(path), {".png", ".jpg", ".jpeg", ".gif", ".webp", ".avif", ".bmp", ".ico"});
}

void noteEmbedAttribute(Element* el, std::string_view name) {
    const bool source = name == "src" || name == "srcdoc";
    if (!source && name != "data" && name != "type") return;
    if (isEmbedTag(el->tagName()) || (source && Element::isFrameHostTag(el->tagName()))) el->markStructureDirty();
}

bool insideShownObject(const Element* el) {
    for (const Element* p = el->parentElement(); p; p = p->parentElement()) {
        const std::string_view tag = p->tagName();
        if (among(tag, {"audio", "AUDIO", "video", "VIDEO"})) return true;
        if ((tag == "object" || tag == "OBJECT") && p->isFrameHost()) return true;
    }
    return false;
}

bool Element::embedsPage() const {
    const std::string& source = frameSource();
    if (source.empty() || (rare_ && rare_->failedFrameSource == source)) return false;
    std::string type = lower(getAttribute("type"));
    type.resize(std::min(type.find_first_of("; "), type.size()));
    if (!type.empty() && !isShownType(type)) return false;
    if (source.compare(0, 5, "blob:") == 0 || source.compare(0, 11, "data:image/") == 0) return true;
    if (source.compare(0, 5, "data:") == 0) return false;
    if (type == "application/pdf") return true;
    const std::string_view path = std::string_view(source).substr(0, source.find_first_of("?#"));
    if (path.empty()) return false;
    return path.back() == '/' || isImagePath(path) ||
           among(extensionOf(path), {".html", ".htm", ".xhtml", ".xht", ".svg", ".xml", ".pdf"});
}

}  // namespace bro::dom
