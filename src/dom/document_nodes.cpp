// Node ownership: the factories every node in this document comes from, the
// clone and adopt algorithms that move nodes between owners, the deferred free
// that keeps a pointer valid while another thread may still be holding it, and
// the liveness answers (ownsNode / isNodeLive / resolveNode) plus the observer
// lists the layers above hang off those events.
//
// Split out of document.cpp, which had grown past the size this repo keeps its
// translation units to. Nothing here resolves style or touches the cascade; it
// is the storage half of a Document and reads as one.

#include "dom/document.h"
#include "dom/control_state.h"
#include "dom/custom_registry.h"
#include "dom/declarative_shadow.h"
#include "dom/insertion.h"
#include "dom/namespaced_attributes.h"
#include "dom/node_iterator.h"
#include "dom/range.h"
#include "dom/scroll_controls.h"
#include "dom/selection.h"
#include "dom/css_transitions.h"
#include "dom/svg_animation.h"
#include <algorithm>
#include <functional>
#include <memory>
#include <vector>

namespace bro::dom {

void Document::noteSvgAnimation(Element* el) {
    if (isSvgAnimationTag(el->tagName())) ensureSvgAnimations().note(el);
}

SvgAnimations& Document::ensureSvgAnimations() {
    if (!svgAnimations_) svgAnimations_ = std::make_unique<SvgAnimations>(*this);
    return *svgAnimations_;
}

Element* Document::createElement(const std::string& tag) {
    auto* elem = allocateNode<Element>(tag);
    elem->setDocument(this);
    return elem;
}

TextNode* Document::createTextNode(const std::string& text) {
    return allocateNode<TextNode>(text);
}

CommentNode* Document::createComment(const std::string& data) {
    return allocateNode<CommentNode>(data);
}

ProcessingInstruction* Document::createProcessingInstruction(const std::string& target, const std::string& data) {
    return allocateNode<ProcessingInstruction>(target, data);
}

CDataSection* Document::createCDataSection(const std::string& data) {
    return allocateNode<CDataSection>(data);
}

AttrStandIn* Document::createAttrStandIn() {
    return allocateNode<AttrStandIn>();
}

DocumentFragment* Document::createDocumentFragment() {
    return allocateNode<DocumentFragment>();
}

Node* Document::cloneNode(Node* src, bool deep) {
    if (!src) return nullptr;

    switch (src->nodeType()) {
        case NodeType::Text:
            if (isCDataSection(src)) return createCDataSection(static_cast<TextNode*>(src)->data());
            return createTextNode(static_cast<TextNode*>(src)->data());
        case NodeType::Comment:
            if (isProcessingInstruction(src)) {
                auto* pi = static_cast<ProcessingInstruction*>(src);
                return createProcessingInstruction(pi->target(), pi->data());
            }
            return createComment(static_cast<CommentNode*>(src)->data());
        case NodeType::DocumentType: {
            auto* dt = static_cast<DocumentType*>(src);
            return createDocumentType(dt->name(), dt->publicId(), dt->systemId());
        }
        case NodeType::DocumentFragment: {
            Node* clone = nullptr;
            if (auto* el = dynamic_cast<Element*>(src)) {
                clone = createElement(el->tagName());
                if (auto* cel = dynamic_cast<Element*>(clone)) {
                    cel->setIsTemplateContent(el->isTemplateContent());
                }
            } else {
                clone = createDocumentFragment();
            }
            if (deep && clone) {
                for (auto* child : src->childNodes()) {
                    if (Node* childClone = cloneNode(child, true))
                        clone->appendChild(childClone);
                }
            }
            return clone;
        }
        case NodeType::Element:
            break;
        default:
            return nullptr;
    }

    auto* srcEl = static_cast<Element*>(src);
    Element* clone = createElement(srcEl->tagName());
    if (!clone) return nullptr;
    if (srcEl->ns() == Element::Namespace::Other) clone->setNamespaceURI(srcEl->namespaceURI());
    else clone->setNs(srcEl->ns());
    clone->setQualifiedName(srcEl->qualifiedName());
    clone->setScriptStarted(srcEl->scriptStarted());
    cloneRegistry(srcEl, clone);

    for (const auto& [name, val] : srcEl->attributes()) clone->setAttribute(name, val);
    // "style" never lives in attributes_ (see Element::setAttribute) — copy the
    // declaration block from StyleProxy, and only when the attribute is really
    // present, so an element with no style attribute doesn't grow one.
    if (srcEl->hasAttribute("style"))
        clone->setAttribute("style", srcEl->style().attributeText());
    copyNamespacedAttributes(srcEl, clone);
    cloneControlState(srcEl, clone);

    if (deep) {
        for (auto* child : srcEl->childNodes()) {
            if (Node* childClone = cloneNode(child, true))
                clone->appendChild(childClone);
        }
        if (srcEl->templateContent()) {
            const ImportRegistryPause ownContent;
            if (Node* fragClone = cloneNode(srcEl->templateContent(), true)) {
                if (auto* fEl = dynamic_cast<Element*>(fragClone)) {
                    clone->setTemplateContent(fEl);
                }
            }
        }
    }

    cloneShadowRootInto(srcEl, clone);

    if (elementClonedCb_) elementClonedCb_(this, srcEl, clone);

    return clone;
}

DocumentType* Document::createDocumentType(const std::string& name, const std::string& publicId,
                                           const std::string& systemId) {
    auto* dt = allocateNode<DocumentType>(name, publicId, systemId);
    dt->setDocument(this);
    return dt;
}

void Document::setDoctype(DocumentType* dt) {
    if (dt == doctype_) return;
    DocumentType* old = doctype_;
    doctype_ = dt;
    swapTopLevel(old, dt, /*atFront=*/true);
    if (old) noteDetachCandidate(old);
}

Node* treeParent(const Node* n) {
    if (Node* p = n->parentNode()) return p;
    Document* doc = n->document();
    return doc && doc->isTopLevel(n) ? doc->documentNode() : nullptr;
}

bool Document::isTopLevel(const Node* n) const {
    if (!n) return false;
    if (n == documentElement_ || n == doctype_) return true;
    if (n->nodeType() != NodeType::Comment || n->parentNode()) return false;
    const auto& kids = documentNode_.childNodes();
    return std::find(kids.begin(), kids.end(), n) != kids.end();
}

// `fresh` where `old` is among the document's children, or, with no `old` to
// take the place of, first or last. Either may be null.
void Document::swapTopLevel(Node* old, Node* fresh, bool atFront) {
    auto& kids = documentNode_.editChildren();
    if (fresh && std::find(kids.begin(), kids.end(), fresh) == kids.end()) {
        const auto at = old ? std::find(kids.begin(), kids.end(), old) : kids.end();
        if (at != kids.end()) {
            *at = fresh;
            return;
        }
        kids.insert(atFront ? kids.begin() : kids.end(), fresh);
    }
    if (old) kids.erase(std::remove(kids.begin(), kids.end(), old), kids.end());
}

// The document's half of Node's childList notices: `n`, one of its children,
// has come or is about to go.
static void tellTopLevel(Document* doc, Node* n, bool added) {
    if (!doc->hasMutationObservers()) return;
    Document::MutationNotice notice;
    notice.target = doc->documentNode();
    (added ? notice.added : notice.removed) = n;
    notice.previousSibling = siblingBefore(n);
    notice.nextSibling = siblingAfter(n);
    doc->notifyMutation(notice);
}

void Document::insertTopLevel(Node* n, Node* before) {
    if (!n || n->parentNode() || n->document() != this) return;
    auto& kids = documentNode_.editChildren();
    const auto was = std::find(kids.begin(), kids.end(), n);
    if (was != kids.end()) kids.erase(was);
    const auto at = kids.insert(std::find(kids.begin(), kids.end(), before), n);
    notifyChildInserted(&documentNode_, static_cast<int>(at - kids.begin()));
    if (n->nodeType() == NodeType::Element) setDocumentElement(static_cast<Element*>(n));
    else if (n->nodeType() == NodeType::DocumentType) setDoctype(static_cast<DocumentType*>(n));
    tellTopLevel(this, n, true);
}

void Document::removeTopLevel(Node* n) {
    if (!isTopLevel(n)) return;
    const auto& kids = documentNode_.childNodes();
    const int index = static_cast<int>(std::find(kids.begin(), kids.end(), n) - kids.begin());
    for (auto* r : liveRanges_) r->onNodeRemoved(n, &documentNode_, index);
    IteratorPosition::onNodeRemoving(n);
    tellTopLevel(this, n, false);
    if (n == documentElement_) {
        setDocumentElement(nullptr);
    } else if (n == doctype_) {
        setDoctype(nullptr);
    } else {
        swapTopLevel(n, nullptr, false);
        noteDetachCandidate(n);
    }
}

ShadowRoot* Document::allocateShadowRoot(Element* host, ShadowRoot::Mode mode) {
    return allocateNode<ShadowRoot>(host, mode);
}

// Move one node's ownership record from `src` into this document. The subtree
// walk is the caller's job (adoptNode) so the whole tree moves before any
// callback observes a half-adopted state.
void Document::adoptOne(Node* node, Document* src) {
    if (src && src != this) {
        // Element ids are per-document: drop the source's registration before
        // the node stops belonging to it, add ours after.
        if (node->nodeType() == NodeType::Element) {
            auto* elem = static_cast<Element*>(node);
            if (!elem->id().empty()) src->unregisterElementId(elem->id(), elem);
            if (elem == src->focusedElement_) src->focusedElement_ = nullptr;
            forgetScrollControls(*src, elem);
            // A scroll offset moves with it, into our registry.
            src->forgetScrolled(elem);
            if (elem->scrollTopValue() != 0.0f || elem->scrollLeftValue() != 0.0f)
                noteScrollOffset(elem, true);
            // So does being a scroll container.
            if (src->scrollContainers().count(elem)) {
                src->forgetScrollContainer(elem);
                noteScrollContainer(elem, true);
            }
            if (src->videoElements().count(elem)) {
                src->noteVideoElement(elem, false);
                noteVideoElement(elem, true);
            }
            if (src->scrollToBottomElements_.count(elem)) {
                src->removeScrollToBottomElement(elem);
                addScrollToBottomElement(elem);
            }
            if (elem->tagName() == "STYLE" || elem->tagName() == "LINK") {
                src->forgetSheetOwner(elem);
                elem->setStyleSheetAdded(false);
            }
            if (!src->topLayer_.empty()) src->removeFromTopLayer(elem);
            if (src->transitionManager_) src->transitionManager_->forgetElement(elem);
            if (src->animationManager_) src->animationManager_->forgetElement(elem);
        } else if (auto* sr = dynamic_cast<ShadowRoot*>(node)) {
            src->forgetShadowScope(sr, /*keepAdopted=*/false);
        }
        // Live ranges in the source document can't span into another document.
        for (auto* r : src->liveRanges_) r->onNodeDestroyed(node);

        auto it = src->ownedNodes_.find(node);
        if (it != src->ownedNodes_.end()) {
            ownedNodes_[node] = std::move(it->second);
            src->ownedNodes_.erase(it);
        }
    }
    node->setDocument(this);
    if (node->nodeType() == NodeType::Element) {
        auto* elem = static_cast<Element*>(node);
        if (!elem->id().empty()) registerElementId(elem->id(), elem);
        noteSvgAnimation(elem);
        // Styles were resolved against the source document's cascade.
        elem->markDirty();
        elem->markStructureDirty();
    }
}

Node* Document::adoptNode(Node* node) {
    if (!node) return nullptr;
    node->setTemplateCopy(false);
    Document* src = node->document();
    if (src) src->removeTopLevel(node);
    if (src == this) {
        // Same document: spec still removes the node from its parent.
        if (auto* p = node->parentNode()) p->removeChild(node);
        return node;
    }
    if (auto* p = node->parentNode()) p->removeChild(node);

    // A live range inside the subtree goes with it.
    if (src && !src->liveRanges_.empty()) {
        const Range* selected = src->selection_ ? src->selection_->getRangeAt(0) : nullptr;
        std::vector<Range*> along;
        for (Range* r : src->liveRanges_) {
            const Node* root = r->startContainer();
            while (root && root != node) root = root->parentNode();
            if (root && r != selected) along.push_back(r);
        }
        for (Range* r : along) r->setDocument(this);
    }

    // Deepest-last walk: every node in the subtree (including shadow roots & template contents) changes owner.
    std::vector<Node*> stack{node};
    while (!stack.empty()) {
        Node* n = stack.back();
        stack.pop_back();
        for (auto* child : n->childNodes()) stack.push_back(child);
        if (n->nodeType() == NodeType::Element) {
            auto* elem = static_cast<Element*>(n);
            if (ShadowRoot* sr = elem->shadowRoot()) stack.push_back(sr);
            if (Element* tc = elem->templateContent()) stack.push_back(tc);
        }
        adoptOne(n, src);
        adoptRegistry(n, src, this);
    }
    markDirty();
    if (!node->parentNode()) noteDetachCandidate(node);
    return node;
}

void Node::setParent(Node* p) {
    if (!p && parent_ && document_) document_->noteDetachCandidate(this);
    parent_ = p;
}

bool Document::isDetachedRoot(const Node* n) const {
    if (!n || n == root_ || n->parentNode() || isTopLevel(n)) return false;
    if (dynamic_cast<const ShadowRoot*>(n)) return false;
    if (const auto* el = dynamic_cast<const Element*>(n)) {
        if (el->templateHost()) return false;
    }
    return true;
}

void Document::freeNode(Node* node) {
    if (!node) return;
    if (isTopLevel(node)) swapTopLevel(node, nullptr, false);
    if (node == doctype_) doctype_ = nullptr;
    if (node == documentElement_) {
        root_ = nullptr;
        documentElement_ = nullptr;
    }
    auto kids = node->childNodes();
    for (auto* child : kids) {
        freeNode(child);
    }
    // Clear any live Range endpoints that still reference this node. Paths
    // like setTextContent and innerHTML-replacement detach children without
    // firing notifyNodeRemoved, so endpoints can outlive the node they
    // point at — this is the last chance to break that reference before
    // the memory is (eventually) freed from pendingFrees_.
    for (auto* r : liveRanges_) {
        r->onNodeDestroyed(node);
    }
    IteratorPosition::onNodeFreed(node);
    // Unregister element id from the lookup map
    if (node->nodeType() == NodeType::Element) {
        auto* elem = static_cast<Element*>(node);
        std::string id = elem->id();
        if (!id.empty())
            unregisterElementId(id, elem);
        // The focused element is about to be deallocated — drop the document's
        // reference so activeElement() can never hand out freed memory. (The
        // engine polls activeElement() on every mouse event: a button that
        // removes itself from its own click handler — focused by the very
        // mousedown that triggered it — would otherwise dangle here and crash
        // the next mousemove. Engine::reapDeadInputPointers scrubs the
        // engine's own cached pointers but not this document-owned one.)
        if (elem == focusedElement_) focusedElement_ = nullptr;
        // A <style> / <link> freed takes its sheet with it (its address may
        // name another element next).
        if (elem->tagName() == "STYLE" || elem->tagName() == "LINK") forgetSheetOwner(elem);
        // Its content, which is no child and is not freed with it, stops
        // being pointed at and becomes a detached tree of its own.
        if (Element* content = elem->templateContent()) {
            elem->setTemplateContent(nullptr);
            if (Document* d = content->document()) d->noteDetachCandidate(content);
        }
        // Free its attached ShadowRoot too instead of orphaning it with a dangling host_.
        if (ShadowRoot* sr = elem->shadowRoot()) {
            forgetShadowScope(sr, /*keepAdopted=*/false);
            elem->clearShadowRoot();
            sr->setHost(nullptr);
            freeNode(sr);
        }
        forgetScrollControls(*this, elem);
        // And the top layer, which the paint and hit-test paths walk.
        if (!topLayer_.empty()) removeFromTopLayer(elem);
        removeScrollToBottomElement(elem);
        forgetScrolled(elem);
        forgetScrollContainer(elem);
        noteVideoElement(elem, false);
        // Same reasoning, one layer up: the CSS transition and animation
        // managers index by raw Element* and dereference the key on the next
        // tick (markDirty() when a transition/animation completes, and the
        // queued transitionend/animationend carries the pointer to
        // dispatchEvent). An element removed while a transition was still
        // running therefore crashed the process on the tick after this node's
        // deferred free drained — which is what a fading toast that removes
        // itself does every single time. Removal cancels both per CSS, so
        // there is no event still owed.
        if (transitionManager_) transitionManager_->forgetElement(elem);
        if (animationManager_) animationManager_->forgetElement(elem);
    }
    // Let the JS layer drop this node's wrapper (raw Element* + elem-map entry)
    // while the memory is still valid. Children were handled by the recursion
    // above. Without this, wrappers created for nodes freed via paths that
    // don't call invalidateWrapper (innerHTML/textContent replacement, range
    // extraction, the orphan-fragment sweep) outlive drainPendingFrees() and
    // dangle — a later property access or sweepOrphanedWrappers() then reads
    for (NodeObserver obs : nodeFreedObservers_) obs(this, node);

    // Move the owning unique_ptr into pendingFrees_ rather than destroying
    // it now. The raster thread may still hold a raw pointer from an
    // in-flight traversal; delaying destruction until both threads are
    // idle keeps those pointers valid for their brief lifetime.
    auto it = ownedNodes_.find(node);
    if (it != ownedNodes_.end()) {
        pendingFrees_.push_back(std::move(it->second));
        pendingSet_.insert(node);
        ownedNodes_.erase(it);
    }
}

void DocumentObservers::addNodeFreedObserver(NodeObserver cb) {
    if (!cb) return;
    for (NodeObserver existing : nodeFreedObservers_)
        if (existing == cb) return;   // idempotent: installing twice is one hook
    nodeFreedObservers_.push_back(cb);
}

void DocumentObservers::addMutationObserver(MutationObserverFn cb) {
    if (!cb) return;
    for (MutationObserverFn existing : mutationObservers_)
        if (existing == cb) return;   // idempotent: installing twice is one hook
    mutationObservers_.push_back(cb);
}

void DocumentObservers::removeMutationObserver(MutationObserverFn cb) {
    mutationObservers_.erase(
        std::remove(mutationObservers_.begin(), mutationObservers_.end(), cb),
        mutationObservers_.end());
}

Document::NodeRetainQuery Document::s_retainQuery = nullptr;

namespace {

bool anyRetained(const Node* n, Document::NodeRetainQuery q) {
    if (q && q(n)) return true;
    for (const Node* c : n->childNodes())
        if (anyRetained(c, q)) return true;
    return false;
}

} // namespace

void Document::freeUnlessRetained(Node* root) {
    if (!root || root->parentNode()) return;
    if (!anyRetained(root, s_retainQuery)) {
        freeNode(root);
        return;
    }
    // The host holds the root: it keeps its whole subtree.
    if (s_retainQuery && s_retainQuery(root)) return;
    // Something below the root is held: keep those parts, free the rest.
    // Unparented directly, as releaseChildrenPreservingElements does — nobody
    // observes a node the host has never seen, so there is no removal to
    // report.
    std::vector<Node*> kids = root->takeChildren();
    for (Node* k : kids) k->setParent(nullptr);
    for (Node* k : kids) freeUnlessRetained(k);
    freeNode(root);
}

void Document::collectDetachedRoots(std::vector<Node*>& out) const {
    std::unordered_set<const Node*> pointedAt;
    for (const auto& [n, _] : ownedNodes_) {
        const auto* el = dynamic_cast<const Element*>(n);
        if (!el) continue;
        if (el->templateContent()) pointedAt.insert(el->templateContent());
        if (el->shadowRoot()) pointedAt.insert(el->shadowRoot());
    }
    for (const auto& [n, _] : ownedNodes_) {
        if (n == root_ || n->parentNode() || isTopLevel(n)) continue;
        if (pointedAt.count(n)) continue;
        if (const auto* sr = dynamic_cast<const ShadowRoot*>(n); sr && sr->options().beside) continue;  // its host's to free
        out.push_back(n);
    }
}

void Document::freeDetachedTree(Node* root) {
    if (!root || root->parentNode() || !ownsNode(root)) return;
    // The template contents and shadow roots hang off elements by pointer,
    // not as children, so freeNode's walk would never reach them. Collected
    // before anything is freed, then freed as trees of their own.
    std::vector<Node*> owned;
    std::vector<Node*> stack{root};
    while (!stack.empty()) {
        Node* n = stack.back();
        stack.pop_back();
        for (Node* c : n->childNodes()) stack.push_back(c);
        auto* el = dynamic_cast<Element*>(n);
        if (!el) continue;
        if (Element* content = el->templateContent()) {
            el->setTemplateContent(nullptr);
            owned.push_back(content);
            stack.push_back(content);
        }
        if (ShadowRoot* sr = el->shadowRoot()) {
            owned.push_back(sr);
            stack.push_back(sr);
        }
    }
    freeNode(root);
    for (Node* n : owned) {
        if (ownsNode(n)) freeNode(n);
    }
}

void Document::notifyMutation(const MutationNotice& notice) {
    if (muteMutationNotices_ > 0) return;
    // By value into a local copy of the list, not by reference into the member:
    // an observer is allowed to disconnect itself, and on the web that is the
    // FIRST thing a one-shot observer does.
    std::vector<MutationObserverFn> snapshot = mutationObservers_;
    for (MutationObserverFn obs : snapshot) obs(this, notice);
}

void DocumentObservers::removeNodeFreedObserver(NodeObserver cb) {
    nodeFreedObservers_.erase(
        std::remove(nodeFreedObservers_.begin(), nodeFreedObservers_.end(), cb),
        nodeFreedObservers_.end());
}

void Document::drainPendingFrees() {
    pendingFrees_.clear();
    pendingSet_.clear();
}

void Document::forEachLiveElement(const std::function<void(Element*)>& fn) {
    if (!fn) return;

    for (auto& [n, _] : ownedNodes_) {
        if (n && n->nodeType() == NodeType::Element)
            fn(static_cast<Element*>(n));
    }

    // pendingFrees_ holds detached subtree roots whose memory is still alive.
    // Their descendants are owned by the root (not necessarily still listed in
    // ownedNodes_), so walk each subtree explicitly.
    std::function<void(Node*)> walk = [&](Node* n) {
        if (!n) return;
        if (n->nodeType() == NodeType::Element)
            fn(static_cast<Element*>(n));
        for (Node* child : n->childNodes()) walk(child);
    };
    for (auto& root : pendingFrees_) walk(root.get());
}

bool Document::ownsNode(const Node* n) const {
    if (!n) return false;
    return ownedNodes_.find(const_cast<Node*>(n)) != ownedNodes_.end();
}

bool Document::isNodeLive(const Node* n) const {
    if (!n) return false;
    Node* key = const_cast<Node*>(n);
    return ownedNodes_.find(key) != ownedNodes_.end() ||
           pendingSet_.find(key) != pendingSet_.end();
}

Node* Document::resolveNode(const Node* ptr, uint32_t id) const {
    if (!ptr) return nullptr;
    Node* key = const_cast<Node*>(ptr);
    // Pointer-value lookup first — never dereference `ptr` until it is proven
    // to be a node this document keeps alive. The id check then closes the
    // ABA hole isNodeLive alone has: if the allocator reused the address for
    // a *new* node, its nodeId (globally monotonic, never recycled) differs
    // and the stale handle resolves to null instead of the impostor.
    if (ownedNodes_.find(key) == ownedNodes_.end() &&
        pendingSet_.find(key) == pendingSet_.end())
        return nullptr;
    return key->nodeId() == id ? key : nullptr;
}

} // namespace bro::dom
