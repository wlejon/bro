#include "dom/element.h"
#include "dom/control_state.h"
#include "dom/details_group.h"
#include "dom/document.h"
#include "dom/embedded_content.h"
#include "dom/namespaced_attributes.h"
#include "dom/scroll_controls.h"
#include "dom/shadow_root.h"
#include "util/log.h"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <mutex>
#include <unordered_set>

namespace bro::dom {

// Node tree mutations live in node.cpp; dirty/paint/scroll invalidation lives
// in element_dirty.cpp; textContent / innerHTML / outerHTML live in
// element_serialize.cpp.

// ---------------------------------------------------------------------------
// Lifecycle & freed-element guard
// ---------------------------------------------------------------------------

#if BRO_DOM_FREED_ELEMENT_GUARD
// See element.h. Function-local static so it outlives every Element (the DOM is
// torn down long before static destruction ordering matters here).
static std::mutex& freedElementsMutex() {
    static std::mutex m;
    return m;
}

static std::unordered_set<const void*>& freedElements() {
    static std::unordered_set<const void*> s;
    return s;
}

bool wasElementFreed(const void* p) {
    std::lock_guard<std::mutex> lock(freedElementsMutex());
    return freedElements().count(p) != 0;
}

void reportFreedElementAccess(const void* p, const char* what) {
    LOG_ERROR("USE-AFTER-FREE: %s dereferenced Element storage at %p that "
              "~Element already destroyed. isAlive()/magic_ cannot catch this "
              "reliably — the probe is itself the use-after-free.",
              what, p);
    std::fflush(nullptr);
    // Not abort(): avoid the Windows error-reporting dialog, which would hang
    // an unattended test run instead of failing it.
    std::_Exit(70);
}
#endif

Element::~Element() {
    // Tell the backing CanvasScene (if any) that its Element is gone, so it
    // drops the layout/detached callbacks that aim at this object before the
    // memory is reclaimed. Without this, a scene whose Element is destroyed via
    // the deferred-free path (drainPendingFrees) — rather than the JS GC
    // finalizer — would dereference freed memory on the next frame's
    // prepareAndSignal()/checkElement(). The engine clears canvasScene_ when it
    // reclaims a scene first, so this never calls into a freed scene.
    if (rare_ && rare_->canvasScene && rare_->canvasSceneOnDestroy) {
        rare_->canvasSceneOnDestroy(rare_->canvasScene);
    }
    magic_ = 0xDEAD;
#if BRO_DOM_FREED_ELEMENT_GUARD
    {
        std::lock_guard<std::mutex> lock(freedElementsMutex());
        freedElements().insert(this);
    }
#endif
}

std::string Element::resolveUrl(const std::string& src) const {
    if (src.size() >= 2 && src[1] == ':') return src;                 // Windows absolute
    if (!src.empty() && (src[0] == '/' || src[0] == '\\')) return src;
    if (!document_) return src;
    const std::string& base = document_->basePath();
    if (base.empty()) return src;
    std::string path = base;
    if (path.back() != '/' && path.back() != '\\') path += '/';
    return path + src;
}

Element::Element(const std::string& tag)
    : tag_(tag)
    , style_(this)
{
#if BRO_DOM_FREED_ELEMENT_GUARD
    // This address is an Element again — retire any stale freed-record for it,
    // so recycled storage never produces a false positive.
    {
        std::lock_guard<std::mutex> lock(freedElementsMutex());
        freedElements().erase(this);
    }
#endif
    for (auto& c : tag_) {
        c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    }
}

// ---------------------------------------------------------------------------
// Tag naming & namespaces
// ---------------------------------------------------------------------------

namespace {
std::string asciiLower(std::string s) {
    for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}
std::string asciiUpper(std::string s) {
    for (char& c : s) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    return s;
}
}  // namespace

void Element::setQualifiedName(const std::string& qualifiedName) {
    if (qualifiedName.empty() || qualifiedName == asciiLower(tag_)) {
        if (rare_) rare_->qualifiedName.clear();
    } else {
        ensureRare().qualifiedName = qualifiedName;
    }
}

std::string Element::qualifiedName() const {
    return (rare_ && !rare_->qualifiedName.empty()) ? rare_->qualifiedName : asciiLower(tag_);
}

std::string Element::localName() const {
    std::string qn = qualifiedName();
    const size_t colon = qn.find(':');
    return colon == std::string::npos ? qn : qn.substr(colon + 1);
}

std::string Element::prefix() const {
    if (!rare_ || rare_->qualifiedName.empty()) return {};
    const size_t colon = rare_->qualifiedName.find(':');
    return colon == std::string::npos ? std::string() : rare_->qualifiedName.substr(0, colon);
}

std::string Element::domTagName() const {
    if (!rare_ || rare_->qualifiedName.empty()) {
        return ns_ == Namespace::HTML ? tag_ : asciiLower(tag_);
    }
    return ns_ == Namespace::HTML ? asciiUpper(rare_->qualifiedName) : rare_->qualifiedName;
}

std::string Element::namespaceURI() const {
    switch (ns_) {
        case Namespace::HTML: return kHtmlNamespace;
        case Namespace::SVG: return kSvgNamespace;
        case Namespace::MathML: return kMathMLNamespace;
        case Namespace::None: return {};
        case Namespace::Other: return rare_ ? rare_->otherNs : std::string();
    }
    return {};
}

void Element::setNamespaceURI(const std::string& uri) {
    if (uri == kHtmlNamespace) setNs(Namespace::HTML);
    else if (uri == kSvgNamespace) setNs(Namespace::SVG);
    else if (uri == kMathMLNamespace) setNs(Namespace::MathML);
    else if (uri.empty()) setNs(Namespace::None);
    else {
        ns_ = Namespace::Other;
        ensureRare().otherNs = uri;
    }
}

// ---------------------------------------------------------------------------
// Attributes
// ---------------------------------------------------------------------------

const std::string& Element::id() const {
    return getAttribute("id");
}

void Element::setId(const std::string& val) {
    setAttribute("id", val);
}

const std::string& Element::className() const {
    return getAttribute("class");
}

void Element::setClassName(const std::string& val) {
    setAttribute("class", val);
}

const std::string& Element::getAttribute(const std::string& name) const {
    if (name == "style") return style_.attributeText();
    auto it = attributes_.find(name);
    if (it != attributes_.end()) {
        return it->second;
    }
    static const std::string kEmpty;
    return kEmpty;
}

const std::string& Element::frameSource() const {
    const std::string& tag = tagName();
    return getAttribute(tag == "object" || tag == "OBJECT" ? "data" : "src");
}

bool Element::hasAttribute(const std::string& name) const {
    // True if the attribute was explicitly set (even to an now-empty
    // declaration block) or if .style has live properties set directly
    // (which implicitly creates the attribute in real DOM too).
    if (name == "style") return hasStyleAttr_ || !style_.empty();
    return attributes_.find(name) != attributes_.end();
}

// Fires an Attributes notice when it goes out of scope. setAttribute has three
// exits and this way it has one notice; the old value is COPIED at
// construction, because the write that follows can move the map's storage out
// from under a reference into it.
//
// Inert unless the document has observers, which is what keeps the copy out of
// a hot path — setAttribute runs on every class toggle in every frame.
namespace {
struct AttributeNoticeGuard {
    Document* doc = nullptr;
    Element* el = nullptr;
    const std::string* name = nullptr;
    std::string oldValue;
    bool hadValue = false;

    AttributeNoticeGuard(Element* element, const std::string& attr,
                         const std::string* previous)
        : el(element), name(&attr) {
        Document* d = element->document();
        if (!d || !d->hasMutationObservers()) return;
        doc = d;
        if (previous) {
            oldValue = *previous;
            hadValue = true;
        }
    }
    ~AttributeNoticeGuard() {
        if (!doc) return;
        Document::MutationNotice notice;
        notice.kind = Document::MutationNotice::Kind::Attributes;
        notice.target = el;
        notice.attributeName = name;
        notice.oldValue = hadValue ? &oldValue : nullptr;
        doc->notifyMutation(notice);
    }
};

// Tells a custom element's class of the write once it is made, a write of the
// value there was included (Element::setCustomAttributeHook).
struct CustomAttributeGuard {
    Element* el = nullptr;
    const std::string& name;
    const std::string* now;
    bool had = false;
    std::string old;

    CustomAttributeGuard(Element* element, const std::string& attr, const std::string* previous,
                         const std::string* value)
        : name(attr), now(value) {
        if (!element->customDefined()) return;
        el = element;
        had = previous != nullptr;
        if (had) old = *previous;
    }
    ~CustomAttributeGuard() {
        if (el) el->tellAttributeHook(name, had ? &old : nullptr, now);
    }
};

// Says so when what an <img> chooses its source by has changed (image_choice.h).
struct ImageAttributeGuard {
    Element* el = nullptr;
    const std::string& name;
    const std::string* now;
    bool had = false;
    std::string old;

    ImageAttributeGuard(Element* element, const std::string& attr, const std::string* previous,
                        const std::string* value)
        : name(attr), now(value) {
        if (!isImageAttribute(element, attr)) return;
        el = element;
        had = previous != nullptr;
        if (had && attr != "src") old = *previous;   // (a src may be a long data: URL)
    }
    ~ImageAttributeGuard() {
        if (el) noteImageAttribute(el, name, had ? &old : nullptr, now);
    }
};

// A <details> opens, closes or changes its group once its attribute is
// written, and after that write's own notice (details_group.h).
struct DetailsAttributeGuard {
    Element* el = nullptr;
    std::string_view name;
    bool had = false;

    DetailsAttributeGuard(Element* element, const std::string& attr, bool present) {
        if ((attr != "open" && attr != "name") || !isHtmlTag(element, "DETAILS")) return;
        el = element;
        name = attr == "open" ? "open" : "name";
        had = present;
    }
    ~DetailsAttributeGuard() {
        if (el) noteDetailsAttribute(el, name, had);
    }
};
}  // namespace

// A child's `slot` or a slot's `name` decides which slot takes which node:
// the assignment is stale and the host's composed children change.
static void slotAttributeChanged(Element* el, const std::string& name) {
    ShadowRoot* sr = nullptr;
    if (name == "slot") {
        Node* parent = el->parentNode();
        if (parent && parent->nodeType() == NodeType::Element) sr = static_cast<Element*>(parent)->shadowRoot();
    } else if (name == "name" && el->tagName() == "SLOT") {
        sr = el->containingShadowRoot();
    }
    if (!sr) return;
    sr->invalidateSlots();
    if (sr->host()) sr->host()->markStructureDirty();
}

// What says which sheet a <link> has, and whether it or a <style> applies.
static void sheetAttributeChanged(Element* el, const std::string& name) {
    if (name != "href" && name != "rel" && name != "media" && name != "type" && name != "disabled") return;
    const std::string& tag = el->tagName();
    if (tag != "LINK" && tag != "STYLE") return;
    if (Document* doc = el->document()) doc->noteSheetAttribute();
}

void Element::setAttribute(const std::string& name, const std::string& val) {
    if (name == "style") {
        // The "style" attribute and the .style CSSOM object (StyleProxy) are
        // the same underlying declaration block in real DOM — route through
        // StyleProxy instead of stashing a second, independent copy in
        // attributes_. Two copies naively concatenated for cascade
        // resolution (the old approach) can't express "a property was
        // removed via .style" — the attribute's original text for that
        // property would linger forever. setCssText() replaces the whole
        // block, matching setAttribute('style', ...) semantics.
        const CustomAttributeGuard custom(this, name, hasAttribute(name) ? &style_.attributeText() : nullptr, &val);
        const bool defined = std::exchange(customDefined_, false);  // told once, by the guard
        style_.setAttributeText(val);
        customDefined_ = defined;
        hasStyleAttr_ = true;
        return;
    }

    auto existing = attributes_.find(name);
    const CustomAttributeGuard custom(this, name, existing != attributes_.end() ? &existing->second : nullptr, &val);
    if (existing != attributes_.end() && existing->second == val) {
        const AttributeNoticeGuard same(this, name, &existing->second);  // it is a write all the same
        // An <img> given the src it has loads it again.
        if (name == "src") noteImageAttribute(this, name, &val, &val);
        return;
    }
    const DetailsAttributeGuard details(this, name, existing != attributes_.end());
    // A :has() above (or beside) this element can read the attribute.
    if (document_) document_->invalidateHasAround(this, /*includeSelf=*/false);

    // setAttribute has three exits from here on (the class branch, the src
    // branch's fallthrough, the plain one), so the notice is fired by a guard
    // on scope exit rather than written out three times. Inert unless someone
    // is observing — which is also what keeps the old-value copy out of the
    // hot path.
    AttributeNoticeGuard notice(this, name,
                                existing != attributes_.end() ? &existing->second
                                                              : nullptr);
    ControlAttributeGuard control(this, name, existing != attributes_.end() ? &existing->second : nullptr);
    const ImageAttributeGuard image(this, name, existing != attributes_.end() ? &existing->second : nullptr, &val);

    if (name == "id" && document_) {
        std::string oldId = getAttribute("id");
        if (!oldId.empty()) document_->unregisterElementId(oldId, this);
        if (!val.empty()) document_->registerElementId(val, this);
    }

    // "class" and "id" feed the selector match and nothing else, so — like an
    // inline-style write — they are style *inputs*: whether geometry moves is
    // only knowable once the cascade re-runs, and resolveStyles() promotes to a
    // layout then. A class toggle that swaps a colour must not reflow the
    // element's subtree. Every other attribute can change content or intrinsic
    // size without any computed-style diff to detect it (img@src, input@value,
    // td@colspan), so those keep the unconditional layout mark.
    if (name == "class") {
        // And a class only re-matches this element's DESCENDANTS if some rule
        // names it in an ancestor position (`.dark .btn`). The common toggle —
        // `row.classList.toggle('on')`, styled by `.row.on` — cannot, so it
        // restyles one element instead of the subtree under it.
        const std::string oldClass =
            existing != attributes_.end() ? existing->second : std::string{};
        attributes_[name] = val;
        if (document_ && !document_->classChangeAffectsDescendants(oldClass, val))
            markStyleDirty();
        else
            markPaintDirty();
        // `.outline.focus + .tag`: the class decides a later sibling's match.
        if (document_ && document_->classChangeAffectsSiblings(oldClass, val)) markLaterSiblingsDirty();
        return;
    }

    attributes_[name] = val;
    noteValidityInput();
    noteEmbedAttribute(this, name);
    sheetAttributeChanged(this, name);
    if (name == "slot" || name == "name") slotAttributeChanged(this, name);
    if (name == "id") {
        markPaintDirty();
        if (document_ && document_->siblingQualifiers()) markLaterSiblingsDirty();
    } else if (name == "src" && (tag_ == "IMG" || tag_ == "img")) {
        // A new src means a new intrinsic size, and the size is only recovered
        // by re-probing the file — which happens in the structure pass
        // (engine::ensureReplacedElements). A plain layout mark would relayout
        // the old dimensions and leave the image sized for its predecessor, so
        // this is one of the few attribute writes that genuinely restructures.
        markStructureDirty();
    } else if (name == "src" && (tag_ == "VIDEO" || tag_ == "video" || tag_ == "AUDIO" || tag_ == "audio")) {
        // `video.setAttribute('src', url)` is the same instruction as
        // `video.src = url` and has to start the same load. When the control
        // does not exist yet the attribute alone suffices —
        // engine::ensureReplacedElements reads it when it builds the control —
        // but once there IS a control, only telling it loads anything, and
        // without this the element kept showing the previous file.
        if (auto* ctrl = replacedControl(); ctrl && !val.empty()) ctrl->onSrcAttributeChanged(val);
        markStructureDirty();
    } else {
        markDirty();
        if (document_ && document_->siblingQualifiers()) markLaterSiblingsDirty();
        if (document_ && name == "src" && (tag_ == "TRACK" || tag_ == "track")) document_->noteTrackAttribute(this);
        if (document_ && name == "controls" && (tag_ == "VIDEO" || tag_ == "AUDIO")) document_->noteTrackAttribute(this);
    }
}

void Element::removeAttribute(const std::string& name) {
    if (name == "style") {
        if (!hasStyleAttr_ && style_.empty()) return;
        if (document_) document_->invalidateHasAround(this, /*includeSelf=*/false);
        const CustomAttributeGuard custom(this, name, &style_.attributeText(), nullptr);
        const bool defined = std::exchange(customDefined_, false);  // as in setAttribute
        style_.setCssText("");
        customDefined_ = defined;
        hasStyleAttr_ = false;
        return;
    }
    auto existing = attributes_.find(name);
    if (existing == attributes_.end()) return;
    const CustomAttributeGuard custom(this, name, &existing->second, nullptr);
    const DetailsAttributeGuard details(this, name, true);
    if (name == "id" && document_) {
        std::string oldId = existing->second;
        if (!oldId.empty()) document_->unregisterElementId(oldId, this);
    }
    if (document_) document_->invalidateHasAround(this, /*includeSelf=*/false);
    const std::string oldValue = existing->second;
    ControlAttributeGuard control(this, name, &oldValue);
    const ImageAttributeGuard image(this, name, &oldValue, nullptr);
    const bool sideways = document_ &&
        (name == "class" ? document_->classChangeAffectsSiblings(oldValue, "")
                         : document_->siblingQualifiers());
    {
        AttributeNoticeGuard notice(this, name, &oldValue);
        const auto at = attributes_.find(name);
        if (at != attributes_.end()) noteAttributeErased(this, static_cast<size_t>(at - attributes_.begin()));
        attributes_.erase(name);
    }
    noteValidityInput();
    noteEmbedAttribute(this, name);
    sheetAttributeChanged(this, name);
    if (name == "slot" || name == "name") slotAttributeChanged(this, name);
    if (name == "class" || name == "id") markPaintDirty();  // see setAttribute
    else markDirty();
    if (sideways) markLaterSiblingsDirty();
    if (document_ && name == "controls" && (tag_ == "VIDEO" || tag_ == "AUDIO")) document_->noteTrackAttribute(this);
}

// ---------------------------------------------------------------------------
// Event listeners
// ---------------------------------------------------------------------------

void Element::addJsListener(const std::string& type) {
    auto& counts = ensureRare().jsListenerCounts;
    for (auto& [k, v] : counts) {
        if (k == type) { ++v; return; }
    }
    counts.emplace_back(type, 1u);
}

void Element::removeJsListener(const std::string& type) {
    if (!rare_) return;
    auto& counts = rare_->jsListenerCounts;
    for (auto it = counts.begin(); it != counts.end(); ++it) {
        if (it->first == type) {
            if (--it->second == 0) counts.erase(it);
            return;
        }
    }
}

bool Element::hasJsListener(const std::string& type) const {
    if (!rare_) return false;
    for (const auto& [k, v] : rare_->jsListenerCounts) {
        if (k == type) return true;
    }
    return false;
}

ListenerHandle Element::addEventListener(const std::string& type, EventCallback cb,
                                         ListenerOptions opts) {
    if (!cb) return ListenerHandle{};
    auto& r = ensureRare();
    if (!r.nativeListeners) r.nativeListeners = std::make_unique<NativeListenerList>();
    return r.nativeListeners->add(type, std::move(cb), opts);
}

bool Element::removeEventListener(ListenerHandle handle) {
    if (!rare_ || !rare_->nativeListeners) return false;
    return rare_->nativeListeners->remove(handle);
}

// ---------------------------------------------------------------------------
// Tree traversal & Shadow DOM
// ---------------------------------------------------------------------------

std::vector<Element*> Element::children() const {
    std::vector<Element*> result;
    for (const auto& child : children_) {
        if (child->nodeType() == NodeType::Element) {
            result.push_back(static_cast<Element*>(child));
        }
    }
    return result;
}

Element* Element::parentElement() const {
    return Node::parentElement();
}

std::vector<Node*> Element::composedChildNodes() const {
    std::vector<Node*> result;
    std::vector<Node*> childList;
    if (hasShadow()) {
        auto* sr = shadowRoot();
        if (!sr->slotsValid()) sr->distributeSlots();
        childList = sr->composedChildren();
    } else {
        childList = childNodes();
    }
    auto* enclosingSR = containingShadowRoot();
    for (auto* child : childList) {
        if (enclosingSR && ShadowRoot::isSlot(child)) {
            for (auto* n : ShadowRoot::flattenedNodes(static_cast<Element*>(child))) result.push_back(n);
            continue;
        }
        result.push_back(child);
    }
    insertScrollControls(result);
    return result;
}

ShadowRoot* Element::containingShadowRoot() const {
    for (auto* p = parent_; p; p = p->parentNode()) {
        if (p->nodeType() == NodeType::DocumentFragment) {
            auto* sr = dynamic_cast<ShadowRoot*>(p);
            if (sr) return sr;
        }
    }
    return nullptr;
}

Element* Element::layoutParent() const {
    if (!parent_) return nullptr;

    // If parent is a ShadowRoot, layout parent is the host element
    if (parent_->nodeType() == NodeType::DocumentFragment) {
        auto* sr = dynamic_cast<ShadowRoot*>(parent_);
        if (sr && sr->options().beside) return sr->host() ? sr->host()->layoutParent() : nullptr;
        return sr ? sr->host() : nullptr;
    }

    if (parent_->nodeType() != NodeType::Element) return nullptr;
    auto* parentElem = static_cast<Element*>(parent_);

    // If the parent element has a shadow DOM, this element was distributed
    // to a <slot> in that shadow tree. The layout parent is the element
    // containing the <slot>, not the host element itself. This matches the
    // composed tree that the layout engine and draw traversal walk.
    if (parentElem->hasShadow()) {
        auto* sr = parentElem->shadowRoot();
        if (sr) {
            auto* slot = sr->assignedSlot(const_cast<Element*>(this));
            // (The slot may itself be assigned to a slot further in, or be the
            // content of another.)
            if (slot) return slot->layoutParent();
        }
    }
    // A slot's own content, shown where the slot is.
    if (ShadowRoot::isSlot(parentElem) && parentElem->containingShadowRoot()) return parentElem->layoutParent();

    return parentElem;
}

ShadowRoot* Element::attachShadow(ShadowRoot::Mode mode) {
    if (shadowRoot()) return nullptr;
    if (!document_) return nullptr;
    auto& r = ensureRare();
    r.shadowRoot = document_->allocateShadowRoot(this, mode);
    markStructureDirty();
    markDirty();
    return r.shadowRoot;
}

// ---------------------------------------------------------------------------
// Replaced-element controls
// ---------------------------------------------------------------------------

// A replaced-element control is what gives its element an intrinsic size:
// LayoutNodeAdapter::intrinsicSize() answers `false` for an <input>/<select>/
// <textarea>/<svg>/<video> that has none, so layout treats it as an ordinary
// empty box — a text field collapses to its padding and border, losing the
// whole line of content height, and the geometry gets cached that way.
//
// The controls are created lazily, by engine::ensureReplacedElements on the
// structure pass, and normally that runs before the first layout. It does not
// have to: anything that lays the document out earlier — bro.menu.show() at
// startup, which resizes the content area and relayouts, is the case that
// found this — leaves clean, control-less boxes behind, and nothing else marks
// these elements when their control finally arrives. So the arrival is the
// mark: layout-dirty here, and every later pass re-measures the control.
//
// `rebuildChildren` additionally rebuilds the element's layout children. Only
// <svg> needs it: LayoutNodeAdapter::buildChildren decides whether to descend
// by asking for the *control* (unlike <select>/<textarea>, which it recognises
// by tag), so a tree built before the ElSvg existed laid the SVG's children
// out as CSS boxes, and dirtying the geometry alone would keep them.
void Element::noteReplacedControlInstalled(bool rebuildChildren) {
    markDirty();
    if (rebuildChildren) markStructureDirty();
}

void Element::setReplacedControl(std::unique_ptr<ReplacedControl> ctrl, ControlKind kind) {
    const ControlKind prevKind = controlKind();
    const ControlKind newKind = ctrl ? ctrl->kind() : ControlKind::None;
    const ControlKind effectiveKind = (kind != ControlKind::None) ? kind : newKind;
    if (ctrl) {
        ensureRare().control = std::move(ctrl);
        noteReplacedControlInstalled(effectiveKind == ControlKind::Svg);
    } else if (rare_ && (kind == ControlKind::None || prevKind == kind)) {
        rare_->control.reset();
    }
    if (effectiveKind == ControlKind::Video || prevKind == ControlKind::Video) {
        if (document_) document_->noteVideoElement(this, controlKind() == ControlKind::Video);
    }
}

}  // namespace bro::dom
