#include "dom/image_choice.h"

#include "dom/control_state.h"
#include "dom/element.h"

#include <cctype>
#include <string_view>

namespace bro::dom {

namespace {

ImageNotice g_notice = nullptr;

bool named(const Node* n, std::string_view upper, std::string_view lower) {
    if (!n || n->nodeType() != NodeType::Element) return false;
    const std::string& tag = static_cast<const Element*>(n)->tagName();
    return tag == upper || tag == lower;
}
bool isImg(const Node* n) { return named(n, "IMG", "img"); }
bool isSource(const Node* n) { return named(n, "SOURCE", "source"); }
bool isPicture(const Node* n) { return named(n, "PICTURE", "picture"); }

void tell(Node* img) {
    if (g_notice) g_notice(static_cast<Element*>(img));
}

// A <source> has a say in the images that come after it.
void tellAfter(Node* source, Node* picture) {
    bool after = false;
    for (Node* n : picture->childNodes()) {
        if (n == source) after = true;
        else if (after && isImg(n)) tell(n);
    }
}

std::string lowered(const std::string& s) {
    std::string out = s;
    for (char& c : out) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return out;
}

// What the attribute's value comes to: other words for the same state are no change.
std::string stateOf(const std::string& name, const std::string* value) {
    if (!value) return {};
    const std::string v = lowered(*value);
    if (name == "crossorigin") return v == "use-credentials" ? v : "anonymous";
    for (const char* word : {"no-referrer", "no-referrer-when-downgrade", "same-origin", "origin", "strict-origin",
                             "origin-when-cross-origin", "strict-origin-when-cross-origin", "unsafe-url"})
        if (v == word) return v;
    return {};
}

}  // namespace

void setImageNotice(ImageNotice notice) { g_notice = notice; }

bool isImageButton(const Element* el) { return inputKindOf(el) == InputKind::Image; }

void noteImageNode(Node* node, Node* parent) {
    if (!g_notice || !node || !isPicture(parent)) return;
    if (isImg(node)) tell(node);
    else if (isSource(node)) tellAfter(node, parent);
}

bool isImageAttribute(const Element* el, const std::string& name) {
    if (isImg(el))
        return name == "src" || name == "srcset" || name == "sizes" || name == "loading" || name == "crossorigin" ||
               name == "referrerpolicy";
    // (Asked before the write, so of an input that may be about to become one.)
    if (name == "src" || name == "type")
        if (isHtmlTag(el, "INPUT")) return true;
    return isSource(el) && (name == "srcset" || name == "sizes" || name == "media" || name == "type" ||
                            name == "width" || name == "height");
}

void noteImageAttribute(Element* el, const std::string& name, const std::string* old, const std::string* now) {
    if (!g_notice || !isImageAttribute(el, name)) return;
    if (isSource(el)) {
        if (isPicture(el->parentNode())) tellAfter(el, el->parentNode());
        return;
    }
    if (!isImg(el)) {
        const bool was = name == "type" && old && inputKindNamed(*old) == InputKind::Image;
        if (isImageButton(el) && !was) tell(el);
        return;
    }
    if ((name == "crossorigin"|| name == "referrerpolicy") && stateOf(name, old) == stateOf(name, now)) return;
    // It is only news to an image that was waiting.
    if (name == "loading" && !static_cast<const Element*>(el)->imageChoice().deferred) return;
    tell(el);
}

}  // namespace bro::dom
