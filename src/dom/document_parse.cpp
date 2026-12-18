// HTML in, tree out: everything that turns markup into this document's nodes.
// The full-document parse(), the gumbo walk both entry points share, the
// innerHTML fragment parse, and the child-list release a fragment parse starts
// from.
//
// Split out of document.cpp, which had grown past the size this repo keeps its
// translation units to. Style resolution, generated content and node ownership
// are the other three halves and live beside this file.

#include "dom/document.h"
#include "dom/document_internal.h"
#include "dom/range.h"
#include "dom/selection.h"
#include "dom/css_transitions.h"
#include "layout/layout_node_adapter.h"
#include "css/parser.h"
#include <gumbo.h>
#include <cctype>
#include <functional>
#include <string>
#include <vector>

namespace bro::dom {

// ---------------------------------------------------------------------------
// Parsing with gumbo
// ---------------------------------------------------------------------------

void Document::parse(const std::string& html, const std::string& authorCss,
                     const std::string& uaCss) {
    std::vector<AuthorSheet> sheets;
    if (!authorCss.empty()) sheets.push_back({authorCss, {}});
    parse(html, sheets, uaCss);
}

void Document::parse(const std::string& html, const std::vector<AuthorSheet>& authorSheets,
                     const std::string& uaCss) {
    // Clear any existing tree
    root_ = nullptr;
    documentElement_ = nullptr;
    doctype_ = nullptr;
    body_ = nullptr;
    focusedElement_ = nullptr;   // ownedNodes_.clear() bypasses freeNode's scrub
    topLayer_.clear();           // likewise
    idMap_.clear();
    // LayoutRoot points into ownedNodes_ via raw Element*; clear it first so
    // we don't hold dangling pointers when ownedNodes_ drops its unique_ptrs.
    layoutRoot_.reset();
    // Any outstanding Range (including the Selection's backing range) points
    // into the tree we're about to destroy. ownedNodes_.clear() bypasses
    // freeNode, so onNodeDestroyed never fires — null endpoints first.
    if (selection_) selection_->removeAllRanges();
    for (auto* r : liveRanges_) {
        if (r) {
            r->onNodeDestroyed(r->startContainer());
            r->onNodeDestroyed(r->endContainer());
        }
    }
    // The CSS transition/animation managers hold raw Element* keys into the
    // storage cleared just below. This path bypasses freeNode(), so the
    // per-node scrub there never runs for them — drop the whole document's
    // entries while the keys are still alive to be compared.
    if (transitionManager_) transitionManager_->forgetDocument(this);
    if (animationManager_) animationManager_->forgetDocument(this);
    for (auto& [n, _] : ownedNodes_) {
        if (n) {
            for (NodeObserver obs : nodeFreedObservers_) obs(this, n);
        }
    }
    scrolled_.clear();
    scrollContainers_.clear();
    videoElements_.clear();
    scrollToBottomElements_.clear();
    detachCandidates_.clear();
    pendingFrees_.clear();
    pendingSet_.clear();
    ownedNodes_.clear();
    cascade_.clear();
    retainedSheets_.clear();

    // Add UA default styles (lowest priority — author styles always win)
    if (!uaCss.empty()) {
        addSheetToCascade(htmlayout::css::parse(uaCss), nullptr,
                          htmlayout::css::Origin::UserAgent);
    }
    // The viewer's sheet (setViewerPrefs), kept across the new page.
    placeViewerSheet();
    for (const auto& rs : retainedSheets_)
        if (rs.viewer) cascade_.addStylesheet(rs.sheet, nullptr, hasMediaContext_ ? &mediaContext_ : nullptr, rs.origin);

    // Add author CSS (app stylesheets), each its own sheet with its own base
    // so its relative URLs (@import, @font-face src) resolve against it.
    for (const auto& as : authorSheets) {
        if (as.css.empty()) continue;
        auto sheet = htmlayout::css::parse(as.css);
        sheet.baseUrl = as.baseUrl;
        addSheetToCascade(std::move(sheet));
        retainedSheets_.back().linked = true;
        retainedSheets_.back().source = as.css;
    }

    // Parse HTML with gumbo
    GumboOutput* output = gumbo_parse(html.c_str());
    if (!output) return;
    if (output->document && output->document->v.document.has_doctype) {
        const GumboDocument& gd = output->document->v.document;
        doctype_ = createDocumentType(gd.name ? gd.name : "", gd.public_identifier ? gd.public_identifier : "",
                                      gd.system_identifier ? gd.system_identifier : "");
    }

    // Find the <html> element in gumbo's tree
    GumboNode* htmlNode = output->root;
    if (htmlNode && htmlNode->type == GUMBO_NODE_ELEMENT) {
        const char* rootTag = gumbo_normalized_tagname(htmlNode->v.element.tag);
        auto* rootElem = allocateNode<Element>(rootTag && rootTag[0] ? rootTag : "html");
        rootElem->setDocument(this);

        // Copy attributes from gumbo root
        GumboVector* attrs = &htmlNode->v.element.attributes;
        for (unsigned int i = 0; i < attrs->length; ++i) {
            auto* attr = static_cast<GumboAttribute*>(attrs->data[i]);
            rootElem->setAttribute(attr->name, attr->value ? attr->value : "");
        }

        root_ = rootElem;
        documentElement_ = rootElem;

        // Build children recursively
        buildTreeFromGumbo(htmlNode, rootElem);
    }

    // Find <body> and extract <style> elements
    if (documentElement_) {
        std::vector<Element*> allElems;
        collectElements(root_, allElems);

        for (auto* elem : allElems) {
            // Find body
            if (!body_ && elem->tagName() == "BODY") {
                body_ = elem;
            }

            // Register IDs
            registerElementId(elem->id(), elem);

            // Extract <style> elements and add their CSS to the cascade
            if (elem->tagName() == "STYLE") {
                std::string css = elem->textContent();
                if (!css.empty()) {
                    addSheetToCascade(htmlayout::css::parse(css));
                    retainedSheets_.back().owner = elem;
                    retainedSheets_.back().source = std::move(css);
                    elem->setStyleSheetAdded(true);
                }
            }
        }
        // The linked sheets parse() was given are the <link rel=stylesheet>
        // elements' (AppLoader read them in document order): each becomes
        // its element's sheet (element.sheet, document.styleSheets), and the
        // sheets take their elements' place in tree order among the <style>s.
        std::vector<Element*> links;
        for (auto* elem : allElems)
            if (elem->tagName() == "LINK" && isStylesheetLink(elem)) links.push_back(elem);
        size_t li = 0;
        for (auto& rs : retainedSheets_)
            if (rs.linked && li < links.size()) rs.owner = links[li++];
        orderSheets(allElems);
        rebuildCascade();
    }
    // The parse pass above added every <style> present in the source, so no
    // reconcile is owed until the DOM next changes.
    styleElsDirty_ = false;

    gumbo_destroy_output(&kGumboDefaultOptions, output);
    dirty_ = false;
}

void Document::buildTreeFromGumbo(::GumboNode* node, Element* parentElem) {
    // GUMBO_NODE_TEMPLATE is a distinct node type carrying a GumboElement, not a
    // GUMBO_NODE_ELEMENT — gumbo splits it out precisely so clients can choose
    // whether to descend (see the comment on the enum in gumbo.h). bro only ever
    // matched GUMBO_NODE_ELEMENT, so every <template> and everything inside it
    // silently vanished from any document parsed straight through gumbo
    // (DOMParser, innerHTML, and the app document itself).
    if (!node || (node->type != GUMBO_NODE_ELEMENT &&
                  node->type != GUMBO_NODE_TEMPLATE)) return;
    auto* gumboElem = &node->v.element;

    for (unsigned int i = 0; i < gumboElem->children.length; ++i) {
        auto* child = static_cast<GumboNode*>(gumboElem->children.data[i]);

        if (child->type == GUMBO_NODE_ELEMENT ||
            child->type == GUMBO_NODE_TEMPLATE) {
            const char* tag = gumbo_normalized_tagname(child->v.element.tag);
            std::string tagStr = (tag && tag[0]) ? tag : "";

            // Handle unknown tags (gumbo returns "" for custom elements)
            if (tagStr.empty()) {
                GumboStringPiece original = child->v.element.original_tag;
                if (original.data && original.length > 0) {
                    // Extract tag name from "<tag-name ..." or "<tag-name>"
                    const char* start = original.data + 1; // skip '<'
                    const char* end = start;
                    while (end < original.data + original.length &&
                           *end != ' ' && *end != '>' && *end != '/' && *end != '\t' && *end != '\n') {
                        ++end;
                    }
                    tagStr = std::string(start, end);
                }
                if (tagStr.empty()) tagStr = "div";
            }

            auto* childElem = allocateNode<Element>(tagStr);
            childElem->setDocument(this);
            switch (child->v.element.tag_namespace) {
                case GUMBO_NAMESPACE_SVG: {
                    childElem->setNs(Element::Namespace::SVG);
                    // The HTML parser's SVG tag-name adjustment (§13.2.6.5):
                    // `lineargradient` in any case is `linearGradient`. The
                    // engine key stays upper-cased; this is the DOM's name.
                    std::string lower = tagStr;
                    for (char& c : lower)
                        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
                    GumboStringPiece piece{lower.data(), lower.size()};
                    const char* adjusted = gumbo_normalize_svg_tagname(&piece);
                    childElem->setQualifiedName(adjusted ? std::string(adjusted) : lower);
                    break;
                }
                case GUMBO_NAMESPACE_MATHML: childElem->setNs(Element::Namespace::MathML); break;
                default: break;
            }

            // Copy attributes
            GumboVector* attrs = &child->v.element.attributes;
            for (unsigned int j = 0; j < attrs->length; ++j) {
                auto* attr = static_cast<GumboAttribute*>(attrs->data[j]);
                std::string attrName = attr->name;
                // Reconstruct namespace prefix for SVG/XML attributes
                switch (attr->attr_namespace) {
                    case GUMBO_ATTR_NAMESPACE_XLINK:
                        attrName = "xlink:" + attrName; break;
                    case GUMBO_ATTR_NAMESPACE_XML:
                        attrName = "xml:" + attrName; break;
                    case GUMBO_ATTR_NAMESPACE_XMLNS:
                        if (attrName != "xmlns") attrName = "xmlns:" + attrName;
                        break;
                    default: break;
                }
                childElem->setAttribute(attrName, attr->value ? attr->value : "");
            }

            if (child->v.element.tag == GUMBO_TAG_SCRIPT) childElem->setScriptStarted(true);
            parentElem->appendChild(childElem);

            if (child->type == GUMBO_NODE_TEMPLATE) {
                // Template children go into a separate DocumentFragment, never
                // the normal child list — that is what makes them inert: not
                // laid out, not painted, not reachable from a document query.
                auto* frag = allocateNode<Element>("#DOCUMENT-FRAGMENT");
                childElem->setTemplateContent(frag);
                buildTreeFromGumbo(child, frag);
            } else {
                buildTreeFromGumbo(child, childElem);
            }

        } else if (child->type == GUMBO_NODE_TEXT ||
                   child->type == GUMBO_NODE_WHITESPACE) {
            const char* text = child->v.text.text;
            if (text && text[0]) {
                auto* textNode = allocateNode<TextNode>(text);
                parentElem->appendChild(textNode);
            }
        } else if (child->type == GUMBO_NODE_COMMENT) {
            const char* data = child->v.text.text;
            auto* commentNode = allocateNode<CommentNode>(data ? data : "");
            parentElem->appendChild(commentNode);
        }
    }
}

// ---------------------------------------------------------------------------
// innerHTML parsing with gumbo
// ---------------------------------------------------------------------------

void Document::parseInnerHTML(Element* parent, const std::string& html) {
    if (!parent) return;

    releaseChildrenPreservingElements(parent);

    if (html.empty()) {
        parent->markStructureDirty();
        return;
    }

    // Parse the fragment in the context of the element receiving it. This is
    // what the HTML fragment parsing algorithm requires, and skipping it is not
    // cosmetic: without a context the tree builder sits in "in body" mode,
    // where <tr>, <td>, <tbody>, <thead>, <tfoot> and <caption> start tags are
    // parse errors and get DROPPED, keeping only their text. So
    //
    //     tbody.innerHTML = '<tr><td>a</td></tr>'
    //
    // used to yield a row-less table of height 0, and setting a <tr>'s
    // innerHTML collapsed its cells into one bare text node. gumbo takes the
    // context as a tag enum; anything it doesn't know (custom elements) falls
    // back to the historical <div> wrapper.
    std::string lowerTag = parent->tagName();
    for (auto& c : lowerTag) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    GumboTag ctxTag = gumbo_tag_enum(lowerTag.c_str());
    // A template's content fragment parses in the template's own context
    // ("in template" mode), where <tr>, <td>, <col>, <option> ... are all
    // legal at the top level — `tmpl.innerHTML = '<tr>...'` keeps its rows.
    if (parent->isTemplateContent()) ctxTag = GUMBO_TAG_TEMPLATE;

    GumboOptions opts = kGumboDefaultOptions;
    std::string wrapper;
    GumboOutput* output = nullptr;

    // Foreign content: markup set into an <svg> / <math> subtree parses in
    // that namespace, so `svg.innerHTML = '<circle/>'` makes an SVG circle.
    // gumbo's fragment mode only takes an HTML-namespace context tag, so the
    // wrapper carries a foreign root and the walk starts inside it.
    const bool foreignCtx = parent->ns() == Element::Namespace::SVG ||
                            parent->ns() == Element::Namespace::MathML;
    const char* foreignRoot = parent->ns() == Element::Namespace::SVG ? "svg" : "math";

    if (foreignCtx) {
        wrapper = std::string("<html><body><div><") + foreignRoot + ">" + html + "</" +
                  foreignRoot + "></div></body></html>";
        output = gumbo_parse_with_options(&opts, wrapper.c_str(), wrapper.length());
    } else if (ctxTag != GUMBO_TAG_UNKNOWN && ctxTag != GUMBO_TAG_LAST) {
        opts.fragment_context = ctxTag;
        opts.fragment_namespace = GUMBO_NAMESPACE_HTML;
        output = gumbo_parse_with_options(&opts, html.c_str(), html.length());
    } else {
        wrapper = "<html><body><div>" + html + "</div></body></html>";
        output = gumbo_parse_with_options(&opts, wrapper.c_str(), wrapper.length());
    }
    if (!output) {
        parent->markStructureDirty();
        return;
    }

    // Navigate to our wrapper div: html > body > div
    std::function<GumboNode*(GumboNode*)> findWrapper = [&](GumboNode* node) -> GumboNode* {
        if (!node || node->type != GUMBO_NODE_ELEMENT) return nullptr;
        GumboVector* children = &node->v.element.children;
        for (unsigned int i = 0; i < children->length; ++i) {
            auto* child = static_cast<GumboNode*>(children->data[i]);
            if (child->type == GUMBO_NODE_ELEMENT) {
                GumboTag tag = child->v.element.tag;
                if (tag == GUMBO_TAG_BODY) {
                    // Look for div inside body
                    GumboVector* bodyChildren = &child->v.element.children;
                    for (unsigned int j = 0; j < bodyChildren->length; ++j) {
                        auto* bodyChild = static_cast<GumboNode*>(bodyChildren->data[j]);
                        if (bodyChild->type == GUMBO_NODE_ELEMENT &&
                            bodyChild->v.element.tag == GUMBO_TAG_DIV) {
                            return bodyChild;
                        }
                    }
                }
                auto* found = findWrapper(child);
                if (found) return found;
            }
        }
        return nullptr;
    };

    // In fragment mode gumbo synthesizes an <html> root and inserts the parsed
    // children straight into it, so that root IS the source node. The wrapper
    // path still has to dig out its <div>.
    GumboNode* source = (opts.fragment_context != GUMBO_TAG_LAST)
                      ? output->root
                      : findWrapper(output->root);
    if (source && foreignCtx) {
        // The wrapper div's one element child is the foreign root.
        GumboNode* root = nullptr;
        GumboVector* kids = &source->v.element.children;
        for (unsigned int i = 0; i < kids->length && !root; ++i) {
            auto* k = static_cast<GumboNode*>(kids->data[i]);
            if (k->type == GUMBO_NODE_ELEMENT) root = k;
        }
        source = root;
    }
    if (source) {
        buildTreeFromGumbo(source, parent);
    }

    gumbo_destroy_output(&opts, output);

    // Extract <style> elements from the fragment and add CSS to the cascade —
    // document-wide, so only when the fragment landed in the document's own
    // tree. Markup parsed into a shadow tree, a template's content, or any
    // detached container is not in the document scope: a shadow root's sheets
    // go in its own scope (ShadowRoot::registerStyleElements), and a detached
    // <style> applies once it is connected (reconcileStyleElements). Adding
    // those here is what leaked every shadow root's <style> to the whole page.
    Node* top = parent;
    while (top->parentNode()) top = top->parentNode();
    const bool inDocumentTree = top == root_;
    std::vector<Element*> newElems;
    for (auto* child : parent->childNodes()) {
        if (child->nodeType() == NodeType::Element)
            collectElements(child, newElems);
    }
    for (auto* elem : newElems) {
        if (inDocumentTree && elem->tagName() == "STYLE") {
            std::string css = elem->textContent();
            if (!css.empty()) {
                addSheetToCascade(htmlayout::css::parse(css));
                retainedSheets_.back().owner = elem;
                retainedSheets_.back().source = css;
                // A sheet inserted before others in tree order belongs before
                // them in the cascade too.
                sheetsStale_ = true;
                // Mark added so the post-mutation reconcile (armed by the
                // markStructureDirty below) doesn't add these rules a second time.
                elem->setStyleSheetAdded(true);
            }
        }
        registerElementId(elem->id(), elem);
    }

    // Only this element's children moved, so only its layout children have to be
    // rebuilt. The document-wide mark would throw away the cached geometry of
    // every subtree in the document — and `host.innerHTML = ...` on one small
    // container is the single most common DOM update an app makes.
    parent->markStructureDirty();
}

static void unregisterSubtreeIds(Document& doc, Node* n) {
    if (!n) return;
    if (n->nodeType() == NodeType::Element) {
        auto* el = static_cast<Element*>(n);
        if (!el->id().empty()) doc.unregisterElementId(el->id(), el);
    }
    for (Node* c : n->childNodes()) unregisterSubtreeIds(doc, c);
}

void Document::releaseChildrenPreservingElements(Node* parent, std::vector<Node*>* deferFree) {
    if (!parent) return;
    // A copy: the loops below unparent and free, both of which would invalidate
    // an iterator into the live vector.
    std::vector<Node*> oldKids = parent->childNodes();
    for (Node* child : oldKids) {
        notifyNodeRemoved(child);
        child->setParent(nullptr);
    }
    parent->childNodes().clear();
    for (Node* child : oldKids) {
        if (child->nodeType() == NodeType::Element) {
            unregisterSubtreeIds(*this, child);
            continue;   // detached, not destroyed — see the header
        }
        if (deferFree) { deferFree->push_back(child); continue; }
        if (s_retainQuery && s_retainQuery(child)) continue;  // the host holds it
        freeNode(child);
    }
}

void Document::replaceAllChildren(Node* parent, const std::function<void()>& fill) {
    if (!parent) return;
    const bool observed = hasMutationObservers();
    std::vector<Node*> removed;
    if (observed) removed = parent->childNodes();
    std::vector<Node*> deferred;
    ++muteMutationNotices_;
    releaseChildrenPreservingElements(parent, &deferred);
    fill();
    --muteMutationNotices_;
    if (observed && (!removed.empty() || !parent->childNodes().empty())) {
        const std::vector<Node*> added = parent->childNodes();
        MutationNotice notice;
        notice.kind = MutationNotice::Kind::ChildList;
        notice.target = parent;
        notice.addedList = &added;
        notice.removedList = &removed;
        notifyMutation(notice);
    }
    // After the notice, so a record can name them: the host's registry now
    // knows every node a record kept, and the retain query answers for it.
    for (Node* n : deferred) {
        if (s_retainQuery && s_retainQuery(n)) continue;
        freeNode(n);
    }
}

} // namespace bro::dom
