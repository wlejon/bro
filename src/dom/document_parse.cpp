// HTML in, tree out: everything that turns markup into this document's nodes.
// The full-document parse(), the walk of the parsed tree both entry points share, the
// innerHTML fragment parse, and the child-list release a fragment parse starts
// from.
//
// Split out of document.cpp, which had grown past the size this repo keeps its
// translation units to. Style resolution, generated content and node ownership
// are the other three halves and live beside this file.

#include "dom/custom_registry.h"
#include "dom/document.h"
#include "dom/document_internal.h"
#include "dom/node_iterator.h"
#include "dom/range.h"
#include "dom/selection.h"
#include "dom/css_transitions.h"
#include "dom/layout_node_adapter.h"
#include "css/parser.h"
#include "html/parser.h"
#include <algorithm>
#include <functional>
#include <string>
#include <vector>

namespace bro::dom {

// ---------------------------------------------------------------------------
// Whole documents
// ---------------------------------------------------------------------------

void Document::parse(const std::string& html, const std::string& authorCss,
                     const std::string& uaCss) {
    std::vector<AuthorSheet> sheets;
    if (!authorCss.empty()) sheets.push_back({authorCss, {}});
    parse(html, sheets, uaCss);
}

void Document::parse(const std::string& html, const std::vector<AuthorSheet>& authorSheets,
                     const std::string& uaCss) {
    parsingPage_ = true;
    struct Parsed {
        bool& flag;
        ~Parsed() { flag = false; }
    } parsed{parsingPage_};
    // Clear any existing tree
    root_ = nullptr;
    documentElement_ = nullptr;
    doctype_ = nullptr;
    documentNode_.editChildren().clear();
    focusedElement_ = nullptr;   // ownedNodes_.clear() bypasses freeNode's scrub
    topLayer_.clear();           // likewise
    fullscreen_.clear();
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
    IteratorPosition::onDocumentGone(this);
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
    linkHrefs_.clear();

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
    // The i-th is the i-th link's, an empty one a link whose sheet is empty
    // or could not be read.
    std::vector<size_t> linkOf;
    for (size_t i = 0; i < authorSheets.size(); ++i) {
        const AuthorSheet& as = authorSheets[i];
        if (as.css.empty()) continue;
        linkOf.push_back(i);
        auto sheet = htmlayout::css::parse(as.css);
        sheet.baseUrl = as.baseUrl;
        sheet.file = as.file;
        addSheetToCascade(std::move(sheet));
        retainedSheets_.back().linked = true;
        retainedSheets_.back().source = as.css;
    }

    namespace html_ns = htmlayout::html;
    // An XHTML or SVG page: setXml before parse().
    html_ns::Tree tree;
    if (xml_) parseXml(html);
    else tree = html_ns::parse(html);
    for (const html_ns::Node* n = xml_ ? nullptr : tree.root->firstChild; n; n = n->next) {
        if (n->type == html_ns::NodeType::Doctype) {
            doctype_ = createDocumentType(n->name, n->publicId, n->systemId);
            documentNode_.editChildren().push_back(doctype_);
        } else if (n->type == html_ns::NodeType::Comment) {
            documentNode_.editChildren().push_back(createComment(n->text));
        } else if (n->type == html_ns::NodeType::ProcessingInstruction) {
            documentNode_.editChildren().push_back(createProcessingInstruction(n->name, n->text));
        } else if (n->type == html_ns::NodeType::Element) {
            auto* rootElem = allocateNode<Element>(n->name);
            rootElem->setDocument(this);
            for (const auto& attr : n->attrs) rootElem->setAttribute(attr.name, attr.value);
            root_ = rootElem;
            documentElement_ = rootElem;
            documentNode_.editChildren().push_back(rootElem);
            appendParsed(*n, rootElem);
        }
    }

    // Register the ids and extract <style> elements
    if (documentElement_) {
        std::vector<Element*> allElems;
        collectElements(root_, allElems);
        size_t htmlAt = 0;

        for (auto* elem : allElems) {
            // Register IDs
            registerElementId(elem->id(), elem);

            // Extract <style> elements and add their CSS to the cascade
            if (isCssStyleElement(elem)) {
                std::string css = elem->textContent();
                addSheetToCascade(css.empty() ? htmlayout::css::Stylesheet{}
                                              : parseStyleElement(elem, css, &html, &htmlAt));
                retainedSheets_.back().owner = elem;
                retainedSheets_.back().source = std::move(css);
                elem->setStyleSheetAdded(true);
            }
        }
        // The linked sheets parse() was given are the <link rel=stylesheet>
        // elements' (AppLoader read them in document order): each becomes
        // its element's sheet (element.sheet, document.styleSheets), and the
        // sheets take their elements' place in tree order among the <style>s.
        // Those an XML page's <?xml-stylesheet?> instructions name come first
        // and have no element.
        std::vector<Element*> links;
        if (xml_) {
            for (Node* n : topLevelNodes()) {
                if (n == documentElement_) break;
                if (!isProcessingInstruction(n) || n->nodeName() != "xml-stylesheet") continue;
                const std::string& data = static_cast<const CommentNode*>(n)->data();
                if (data.find("href") != std::string::npos && data.find("alternate=\"yes\"") == std::string::npos)
                    links.push_back(nullptr);
            }
        }
        for (auto* elem : allElems) {
            if (elem->tagName() != "LINK" || !isStylesheetLink(elem)) continue;
            const std::string& href = elem->getAttribute("href");
            if (href.find_first_not_of(" \t\r\n\f") == std::string::npos) continue;
            links.push_back(elem);
            linkHrefs_.emplace(elem, href);  // loaded (or not) already
        }
        size_t li = 0;
        for (auto& rs : retainedSheets_) {
            if (!rs.linked || li >= linkOf.size()) continue;
            const size_t at = linkOf[li++];
            if (at < links.size()) rs.owner = links[at];
        }
        orderSheets(allElems);
        rebuildCascade();
    }
    // The parse pass above added every <style> present in the source, so no
    // reconcile is owed until the DOM next changes.
    styleElsDirty_ = false;

    dirty_ = false;
}

void Document::appendParsed(const htmlayout::html::Node& from, Element* to) {
    using htmlayout::html::NodeType;
    using htmlayout::html::Ns;
    using htmlayout::html::Tag;
    for (const auto* child = from.firstChild; child; child = child->next) {
        switch (child->type) {
            case NodeType::Element: {
                auto* elem = allocateNode<Element>(child->name);
                elem->setDocument(this);
                if (child->ns == Ns::Svg) {
                    elem->setNs(Element::Namespace::SVG);
                    // The engine key is upper-cased; this is the DOM's name.
                    elem->setQualifiedName(child->name);
                } else if (child->ns == Ns::MathMl) {
                    elem->setNs(Element::Namespace::MathML);
                }
                for (const auto& attr : child->attrs) elem->setAttribute(attr.name, attr.value);
                inheritRegistry(to, elem);
                if (child->tag == Tag::Script) {
                    // A template's are inert, not started: its clones run.
                    const Node* top = to;
                    while (top->parentNode()) top = top->parentNode();
                    elem->setScriptStarted(top->nodeType() != dom::NodeType::DocumentFragment);
                    elem->setScriptForceAsync(false);
                }
                to->appendChild(elem);
                if (child->content) {
                    // A template's children go into a separate DocumentFragment,
                    // never the normal child list. That is what makes them inert:
                    // not laid out, not painted, not reachable from a query.
                    auto* frag = allocateNode<Element>("#DOCUMENT-FRAGMENT");
                    elem->setTemplateContent(frag);
                    appendParsed(*child->content, frag);
                }
                appendParsed(*child, elem);
                break;
            }
            case NodeType::Text: to->appendChild(allocateNode<TextNode>(child->text)); break;
            case NodeType::Comment: to->appendChild(allocateNode<CommentNode>(child->text)); break;
            case NodeType::ProcessingInstruction:
                to->appendChild(createProcessingInstruction(child->name, child->text));
                break;
            default: break;
        }
    }
}

// ---------------------------------------------------------------------------
// innerHTML
// ---------------------------------------------------------------------------

void Document::parseInnerHTML(Element* parent, const std::string& html) {
    if (!parent) return;

    releaseChildrenPreservingElements(parent);

    if (html.empty()) {
        parent->markStructureDirty();
        return;
    }

    // Parsed in the context of the element receiving it: what the markup means
    // depends on it. `tbody.innerHTML = '<tr>...'` keeps its rows, a template's
    // content takes any of them, and `svg.innerHTML = '<circle/>'` makes an SVG
    // circle.
    htmlayout::html::FragmentContext context;
    std::string contextName = parent->isTemplateContent() ? "template" : parent->qualifiedName();
    context.name = contextName;
    if (parent->ns() == Element::Namespace::SVG) context.ns = htmlayout::html::Ns::Svg;
    else if (parent->ns() == Element::Namespace::MathML) context.ns = htmlayout::html::Ns::MathMl;
    const std::string encoding = parent->getAttribute("encoding");
    context.encoding = encoding;
    for (const Node* n = parent; n && !context.insideForm; n = n->parentNode())
        context.insideForm = n->nodeType() == NodeType::Element && static_cast<const Element*>(n)->tagName() == "FORM";
    appendParsed(*htmlayout::html::parseFragment(html, context).root, parent);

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
        if (inDocumentTree && isCssStyleElement(elem)) {
            std::string css = elem->textContent();
            if (!css.empty()) {
                addSheetToCascade(parseStyleElement(elem, css));
                retainedSheets_.back().owner = elem;
                retainedSheets_.back().source = css;
                // A sheet inserted before others in tree order belongs before
                // them in the cascade too.
                sheetsStale_ = true;
                // Mark added so the post-mutation reconcile (armed by the
                // markStructureDirty below) doesn't add these rules a second time.
                elem->setStyleSheetAdded(true);
                if (s_sheetLoader) s_sheetLoader(elem);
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
    for (Node* child : oldKids) notifyNodeRemoved(child);
    parent->releaseChildren();
    if (!oldKids.empty()) {
        const bool hadSlots = std::any_of(oldKids.begin(), oldKids.end(), [](Node* n) { return ShadowRoot::containsSlot(n); });
        if (parent->nodeType() == NodeType::Element) {
            auto* el = static_cast<Element*>(parent);
            if (ShadowRoot* sr = el->shadowRoot()) sr->invalidateSlots();
            if (ShadowRoot* sr = el->containingShadowRoot()) sr->shadowChildChanged(el, nullptr, hadSlots);
        } else if (auto* sr = dynamic_cast<ShadowRoot*>(parent)) {
            sr->shadowChildChanged(sr, nullptr, hadSlots);
        }
    }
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
