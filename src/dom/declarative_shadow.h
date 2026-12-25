#pragma once

// Shadow roots written in markup: <template shadowrootmode="open|closed">
// whose parent becomes the host (HTML §4.12.3). The parser reads such a
// template like any other, and the entry points that allow declarative shadow
// roots (a page load, setHTMLUnsafe, parseHTMLUnsafe) turn them into shadow
// roots here. innerHTML and DOMParser never call this, so there the template
// stays a template.

#include <string>

namespace bro::dom {

class Document;
class Element;
class Node;
class ShadowRoot;

// Whether attachShadow may give `el` a shadow root: a custom element name or
// one of the HTML elements the DOM standard lists.
bool isValidShadowHost(const Element* el);

// Asked of a valid host before its markup gives it a shadow root: false for a
// custom element whose class has disabled them.
void setShadowHostQuery(bool (*allowed)(Element* el));

// Every declarative shadow root below `root`, in template contents and in the
// new shadow roots too. A template that is a direct child of `root` stays: its
// parent was the parser's context, not an element it made.
void attachDeclarativeShadowRoots(Node* root);
// The same for a document just parsed.
void attachDeclarativeShadowRoots(Document* doc);

// setHTMLUnsafe: innerHTML's replacement of the children, with declarative
// shadow roots.
void setHtmlUnsafe(Element* el, const std::string& html);
void setHtmlUnsafe(ShadowRoot* root, const std::string& html, Document* doc);

// The cloning steps for `src`'s shadow root, when it is clonable: `clone`
// gets one of the same kind with a copy of its tree.
void cloneShadowRootInto(const Element* src, Element* clone);

} // namespace bro::dom
