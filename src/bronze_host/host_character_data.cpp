// CharacterData, Text, CDATASection, Comment and ProcessingInstruction: their
// prototypes' members, over dom::TextNode and dom::CommentNode (which share
// every method and no base class) and the two that extend them (xml_nodes.h).
//
// Offsets are UTF-16, storage is UTF-8: every index a script gives counts
// JS string units and is converted before it reaches the DOM, and a length
// reported back is converted the other way (dom/text_offsets.h).

#include "bronze_host/bronze_host.h"
#include "bronze_host/host_builder.h"
#include "bronze_host/host_element.h"
#include "bronze_host/host_html_interfaces.h"
#include "bronze_host/host_node_sweep.h"
#include "bronze_host/host_node.h"
#include "bronze_host/host_shadow_dom.h"
#include "bronze_host/host_values.h"

#include "dom/comment_node.h"
#include "dom/document.h"
#include "dom/insertion.h"
#include "dom/pseudo_attributes.h"
#include "dom/text_node.h"
#include "dom/text_offsets.h"
#include "dom/xml_nodes.h"

#include <algorithm>
#include <string>

namespace bro::bronze_host {

namespace {

// The receiver's node, which is character data.
dom::Node* chars(Value self) {
    dom::Node* n = hostNodeOf(self);
    if (!dom::characterDataOf(n)) ev::throwTypeError("Illegal invocation");
    return n;
}

const std::string& dataOf(dom::Node* n) { return *dom::characterDataOf(n); }

void setData(dom::Node* n, const std::string& s) {
    if (n->nodeType() == dom::NodeType::Text) static_cast<dom::TextNode*>(n)->setData(s);
    else static_cast<dom::CommentNode*>(n)->setData(s);
}

void replaceData(dom::Node* n, size_t offset, size_t count, const std::string& s) {
    if (n->nodeType() == dom::NodeType::Text) static_cast<dom::TextNode*>(n)->replaceData(offset, count, s);
    else static_cast<dom::CommentNode*>(n)->replaceData(offset, count, s);
}

void require(std::span<const Value> a, size_t count, const char* member) {
    if (count > 0 && !hasArg(a, count - 1)) {
        ev::throwTypeError(std::string("Failed to execute '") + member + "' on 'CharacterData': " +
                           std::to_string(count) + " argument" + (count == 1 ? "" : "s") + " required.");
    }
}

struct Bytes { size_t offset; size_t count; };

// [offset, offset + count) in `s`, in bytes; an offset past the end throws.
Bytes bytesOf(const std::string& s, uint32_t offset, uint32_t count, const char* member) {
    const uint32_t length = static_cast<uint32_t>(dom::utf16Length(s));
    if (offset > length) {
        ev::throwValue(hostMakeDomError("IndexSizeError", std::string("Failed to execute '") + member +
                                                              "' on 'CharacterData': The offset " +
                                                              std::to_string(offset) + " is greater than the node's length (" +
                                                              std::to_string(length) + ")."));
    }
    const uint32_t end = offset + std::min(count, length - offset);
    const size_t from = static_cast<size_t>(dom::utf16ToUtf8Byte(s, static_cast<int>(offset)));
    const size_t to = static_cast<size_t>(dom::utf16ToUtf8Byte(s, static_cast<int>(end)));
    return {from, to - from};
}

Value splitText(Value self, std::span<const Value> a) {
    dom::Node* n = chars(self);
    if (n->nodeType() != dom::NodeType::Text) return ev::throwTypeError("Illegal invocation");
    require(a, 1, "splitText");
    auto* text = static_cast<dom::TextNode*>(n);
    dom::Document* doc = text->document();
    if (!doc) return ev::null();
    const size_t cut = bytesOf(text->data(), u32At(a, 0), 0, "splitText").offset;
    const size_t rest = text->data().size() - cut;
    dom::TextNode* tail = doc->createTextNode(text->data().substr(cut));
    if (dom::Node* parent = text->parentNode()) {
        parent->insertBefore(tail, dom::siblingAfter(text));
        doc->notifyTextSplit(text, static_cast<int>(cut), tail);
    }
    text->deleteData(cut, rest);
    return hostNodeValue(tail);
}

Value wholeText(Value self, std::span<const Value>) {
    dom::Node* n = chars(self);
    if (n->nodeType() != dom::NodeType::Text) return ev::throwTypeError("Illegal invocation");
    const dom::Node* parent = n->parentNode();
    if (!parent) return ev::fromUtf8(dataOf(n));
    const auto& kids = parent->childNodes();
    size_t at = childIndexOf(kids, n);
    while (at > 0 && kids[at - 1]->nodeType() == dom::NodeType::Text) --at;
    std::string out;
    for (; at < kids.size() && kids[at]->nodeType() == dom::NodeType::Text; ++at) out += dataOf(kids[at]);
    return ev::fromUtf8(out);
}

dom::Node* instruction(Value self) {
    dom::Node* n = hostNodeOf(self);
    if (!dom::isProcessingInstruction(n)) ev::throwTypeError("Illegal invocation");
    return n;
}

// The place of `name`, or all.size().
size_t pseudoIndex(const dom::PseudoAttributes& all, const std::string& name) {
    size_t i = 0;
    while (i < all.size() && all[i].first != name) ++i;
    return i;
}

void requirePseudoAttribute(const std::string& name, const std::string& value) {
    if (dom::isXmlName(name) && dom::isXmlText(value)) return;
    ev::throwValue(hostMakeDomError("InvalidCharacterError",
                                    "'" + name + "' or its value is not valid in a processing instruction."));
}

dom::Element* elementSibling(dom::Node* n, bool after) {
    do {
        n = after ? dom::siblingAfter(n) : dom::siblingBefore(n);
    } while (n && n->nodeType() != dom::NodeType::Element);
    return static_cast<dom::Element*>(n);
}

}  // namespace

void decorateCharacterDataProto(ObjectBuilder& b) {
    b.accessor("nodeType", [](Value self, std::span<const Value>) {
        return ev::fromDouble(chars(self)->domType());
    }, nullptr);
    b.accessor("nodeName", [](Value self, std::span<const Value>) {
        return ev::fromUtf8(chars(self)->nodeName());
    }, nullptr);
    // Three names for one string; null is "" ([LegacyNullToEmptyString]),
    // and to `data` undefined is "undefined".
    const auto get = [](Value self, std::span<const Value>) { return ev::fromUtf8(dataOf(chars(self))); };
    b.accessor("data", get, [](Value self, std::span<const Value> a) {
        dom::Node* n = chars(self);
        const Value v = argAt(a, 0);
        setData(n, ev::isNull(v) ? std::string() : hostDomString(v));
        return ev::undefined();
    });
    for (const char* name : {"nodeValue", "textContent"}) {
        b.accessor(name, get, [](Value self, std::span<const Value> a) {
            dom::Node* n = chars(self);
            const Value v = argAt(a, 0);
            setData(n, ev::isNull(v) || ev::isUndefined(v) ? std::string() : hostDomString(v));
            return ev::undefined();
        });
    }
    b.accessor("length", [](Value self, std::span<const Value>) {
        return ev::fromDouble(dom::utf16Length(dataOf(chars(self))));
    }, nullptr);
    b.def("substringData", 2, [](Value self, std::span<const Value> a) {
        const std::string& s = dataOf(chars(self));
        require(a, 2, "substringData");
        const Bytes r = bytesOf(s, u32At(a, 0), u32At(a, 1), "substringData");
        return ev::fromUtf8(s.substr(r.offset, r.count));
    });
    b.def("appendData", 1, [](Value self, std::span<const Value> a) {
        dom::Node* n = chars(self);
        // (One declared parameter: a missing one arrives as undefined, and
        // appendData(undefined) appends "undefined".)
        if (a.empty()) require(a, 1, "appendData");
        const std::string s = hostDomString(a[0]);
        replaceData(n, dataOf(n).size(), 0, s);
        return ev::undefined();
    });
    b.def("insertData", 2, [](Value self, std::span<const Value> a) {
        dom::Node* n = chars(self);
        require(a, 1, "insertData");
        if (a.size() < 2) require(a, 2, "insertData");
        const std::string s = hostDomString(a[1]);
        replaceData(n, bytesOf(dataOf(n), u32At(a, 0), 0, "insertData").offset, 0, s);
        return ev::undefined();
    });
    b.def("deleteData", 2, [](Value self, std::span<const Value> a) {
        dom::Node* n = chars(self);
        require(a, 2, "deleteData");
        const Bytes r = bytesOf(dataOf(n), u32At(a, 0), u32At(a, 1), "deleteData");
        replaceData(n, r.offset, r.count, {});
        return ev::undefined();
    });
    b.def("replaceData", 3, [](Value self, std::span<const Value> a) {
        dom::Node* n = chars(self);
        require(a, 2, "replaceData");
        if (a.size() < 3) require(a, 3, "replaceData");
        const std::string s = hostDomString(a[2]);
        const Bytes r = bytesOf(dataOf(n), u32At(a, 0), u32At(a, 1), "replaceData");
        replaceData(n, r.offset, r.count, s);
        return ev::undefined();
    });
    b.accessor("nextElementSibling", [](Value self, std::span<const Value>) {
        return hostElementValue(elementSibling(chars(self), true));
    }, nullptr);
    b.accessor("previousElementSibling", [](Value self, std::span<const Value>) {
        return hostElementValue(elementSibling(chars(self), false));
    }, nullptr);
    installChildNodeMethods(b);
}

void decorateTextProto(ObjectBuilder& b) {
    b.def("splitText", 1, splitText);
    b.accessor("wholeText", wholeText, nullptr);
    b.accessor("assignedSlot", assignedSlotOf, nullptr);
}

void decorateProcessingInstructionProto(ObjectBuilder& b) {
    b.accessor("target", [](Value self, std::span<const Value>) {
        dom::Node* n = hostNodeOf(self);
        if (!dom::isProcessingInstruction(n)) ev::throwTypeError("Illegal invocation");
        return ev::fromUtf8(n->nodeName());
    }, nullptr);

    // Its attributes (dom/pseudo_attributes.h), read from the data each time.
    // A write replaces the data whole.
    b.def("hasAttributes", 0, [](Value self, std::span<const Value>) {
        return ev::fromBool(!dom::parsePseudoAttributes(dataOf(instruction(self))).empty());
    });
    b.def("getAttributeNames", 0, [](Value self, std::span<const Value>) {
        const dom::PseudoAttributes all = dom::parsePseudoAttributes(dataOf(instruction(self)));
        return hostArrayOf(all.size(), [&all](size_t i) { return ev::fromUtf8(all[i].first); });
    });
    b.def("getAttribute", 1, [](Value self, std::span<const Value> a) {
        const dom::PseudoAttributes all = dom::parsePseudoAttributes(dataOf(instruction(self)));
        const size_t at = pseudoIndex(all, hostDomString(argAt(a, 0)));
        return at < all.size() ? ev::fromUtf8(all[at].second) : ev::null();
    });
    b.def("hasAttribute", 1, [](Value self, std::span<const Value> a) {
        const dom::PseudoAttributes all = dom::parsePseudoAttributes(dataOf(instruction(self)));
        return ev::fromBool(pseudoIndex(all, hostDomString(argAt(a, 0))) < all.size());
    });
    b.def("setAttribute", 2, [](Value self, std::span<const Value> a) {
        const std::string name = hostDomString(argAt(a, 0)), value = hostDomString(argAt(a, 1));
        requirePseudoAttribute(name, value);
        dom::Node* n = instruction(self);
        dom::PseudoAttributes all = dom::parsePseudoAttributes(dataOf(n));
        const size_t at = pseudoIndex(all, name);
        if (at < all.size()) all[at].second = value;
        else all.emplace_back(name, value);
        setData(n, dom::writePseudoAttributes(all));
        return ev::undefined();
    });
    b.def("removeAttribute", 1, [](Value self, std::span<const Value> a) {
        dom::Node* n = instruction(self);
        dom::PseudoAttributes all = dom::parsePseudoAttributes(dataOf(n));
        const size_t at = pseudoIndex(all, hostDomString(argAt(a, 0)));
        if (at == all.size()) return ev::undefined();
        all.erase(all.begin() + static_cast<std::ptrdiff_t>(at));
        setData(n, dom::writePseudoAttributes(all));
        return ev::undefined();
    });
    b.def("toggleAttribute", 1, [](Value self, std::span<const Value> a) {
        const std::string name = hostDomString(argAt(a, 0));
        requirePseudoAttribute(name, {});
        dom::Node* n = instruction(self);
        dom::PseudoAttributes all = dom::parsePseudoAttributes(dataOf(n));
        const size_t at = pseudoIndex(all, name);
        const bool had = at < all.size();
        const bool want = a.size() > 1 && !ev::isUndefined(a[1]) ? ev::toBool(a[1]) : !had;
        if (want == had) return ev::fromBool(want);
        if (want) all.emplace_back(name, std::string());
        else all.erase(all.begin() + static_cast<std::ptrdiff_t>(at));
        setData(n, dom::writePseudoAttributes(all));
        return ev::fromBool(want);
    });
}

Value makeCharacterDataValue(dom::Node* node) {
    if (!dom::characterDataOf(node)) return ev::null();
    HostNodeState* st = hostNodeStateFor(node);
    const HostClass& cls = dom::isCDataSection(node)                      ? cdataSectionHostClass()
                           : dom::isProcessingInstruction(node)           ? processingInstructionHostClass()
                           : node->nodeType() == dom::NodeType::Text      ? textHostClass()
                                                                          : commentHostClass();
    return cls.make(st, stateHandleDtor(st));
}

}  // namespace bro::bronze_host
