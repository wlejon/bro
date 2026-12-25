#pragma once

// Markup out of a tree: the HTML fragment serialization algorithm (HTML
// §13.3, what innerHTML / outerHTML read) and the XML serialization
// algorithm (DOM Parsing §3.2, XMLSerializer), both as Chromium writes them.

#include <string>
#include <vector>

namespace bro::dom {

class Node;
class Document;
class ShadowRoot;

// innerHTML: `node`'s children (a <template>'s content), HTML-serialized.
std::string serializeHtmlChildren(const Node* node);
// outerHTML: `node` itself, HTML-serialized.
std::string serializeHtmlNode(const Node* node);
// getHTML: innerHTML with the shadow roots `shadow` names, and every
// serializable one if it says so, written as <template shadowrootmode>
// elements, `node`'s own before its children.
struct HtmlShadowOptions {
    bool serializableShadowRoots = false;
    std::vector<const ShadowRoot*> shadowRoots;
};
std::string serializeHtmlWithShadow(const Node* node, const HtmlShadowOptions& shadow);
// XMLSerializer.serializeToString(node): an element (with the namespace
// declarations its subtree needs), text, comment, doctype, fragment, or a
// whole document (`doc` set, `node` null).
std::string serializeXml(const Node* node, const Document* doc = nullptr);

} // namespace bro::dom
