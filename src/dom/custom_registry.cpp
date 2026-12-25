#include "dom/custom_registry.h"

#include "dom/document.h"
#include "dom/element.h"
#include "dom/shadow_root.h"

#include <algorithm>
#include <string>
#include <unordered_map>

namespace bro::dom {

struct RegistrySlot {
    static RegistryId get(const Element* el) { return el->rare_ ? el->rare_->customRegistry : kWindowRegistry; }
    static void set(Element* el, RegistryId id) {
        if (id != kWindowRegistry || el->rare_) el->ensureRare().customRegistry = id;
    }
};

namespace {

bool g_inUse = false;
RegistryId g_last = kNullRegistry;
thread_local ImportRegistry* t_import = nullptr;

// Compared, and followed only once isLiveDocument has said they are there.
std::unordered_map<RegistryId, std::vector<const Document*>>& documentsUsed() {
    static auto* map = new std::unordered_map<RegistryId, std::vector<const Document*>>();
    return *map;
}

void noteUse(RegistryId id, const Document* doc) {
    if (id != kWindowRegistry) g_inUse = true;
    if (!isScopedRegistry(id) || !doc) return;
    std::vector<const Document*>& docs = documentsUsed()[id];
    if (!docs.empty() && docs.back() == doc) return;
    if (std::find(docs.begin(), docs.end(), doc) == docs.end()) docs.push_back(doc);
}

RegistryId inEffect(RegistryId id, const Document* doc) {
    return id == kWindowRegistry && doc && !doc->hasWindow() ? kNullRegistry : id;
}

const Document* documentOf(const ShadowRoot* root) {
    return root->document() || !root->host() ? root->document() : root->host()->document();
}

// The registry of `parent` as the thing around a child, or false where it is
// no element and no shadow root.
bool registryAround(const Node* parent, RegistryId& out) {
    if (const auto* root = dynamic_cast<const ShadowRoot*>(parent)) {
        out = registryOf(root);
        return true;
    }
    const auto* el = dynamic_cast<const Element*>(parent);
    if (!el) return false;
    if (el->isTemplateContent()) out = kNullRegistry;
    else if (el->nodeType() == NodeType::Element) out = registryOf(el);
    else return false;
    return true;
}

RegistryId ownRegistry(const Node* node) {
    if (const auto* root = dynamic_cast<const ShadowRoot*>(node)) return root->options().registry;
    const auto* el = dynamic_cast<const Element*>(node);
    return el && !el->isTemplateContent() ? RegistrySlot::get(el) : kWindowRegistry;
}

}  // namespace

RegistryId newScopedRegistry() { return ++g_last; }
bool registriesInUse() { return g_inUse; }

RegistryId registryOf(const Element* el) { return inEffect(RegistrySlot::get(el), el->document()); }
RegistryId registryOf(const ShadowRoot* root) { return inEffect(root->options().registry, documentOf(root)); }
RegistryId registryOf(const Document* doc) {
    if (doc->hasWindow()) return kWindowRegistry;
    return doc->scopedRegistry() ? doc->scopedRegistry() : kNullRegistry;
}

bool inTemplateContent(const Node* node) {
    while (node) {
        if (const Node* parent = node->parentNode()) {
            node = parent;
        } else if (const auto* root = dynamic_cast<const ShadowRoot*>(node)) {
            node = root->host();
        } else {
            const auto* el = dynamic_cast<const Element*>(node);
            return node->templateCopy() || (el && el->isTemplateContent());
        }
    }
    return false;
}

void setRegistry(Element* el, RegistryId id) {
    RegistrySlot::set(el, id);
    noteUse(id, el->document());
}

void setRegistry(ShadowRoot* root, RegistryId id) {
    root->options().registry = id;
    noteUse(id, documentOf(root));
}

void setRegistry(Document* doc, RegistryId id) {
    if (doc->hasWindow()) return;
    doc->setScopedRegistry(isScopedRegistry(id) ? id : 0);
    noteUse(id, doc);
}

RegistryId documentRegistry(const Document* doc) { return doc ? doc->scopedRegistry() : kWindowRegistry; }

void inheritRegistry(const Node* parent, Element* made) {
    if (g_inUse) {
        if (const RegistryId id = ownRegistry(parent); id != kWindowRegistry) setRegistry(made, id);
    }
    static const std::string kAttribute = "customelementregistry";
    if (made->ns() == Element::Namespace::HTML && !made->attributes().empty() && made->hasAttribute(kAttribute) &&
        !inTemplateContent(parent))
        setRegistry(made, kNullRegistry);
}

void inheritRegistryWithin(ShadowRoot* root) {
    if (inTemplateContent(root)) return;
    std::vector<Node*> stack{root};
    while (!stack.empty()) {
        Node* parent = stack.back();
        stack.pop_back();
        for (Node* kid : parent->childNodes()) {
            if (kid->nodeType() != NodeType::Element) continue;
            inheritRegistry(parent, static_cast<Element*>(kid));
            stack.push_back(kid);
        }
    }
}

void standInForRegistry(const Node* parent, Element* scratch) {
    if (!g_inUse || !parent) return;
    if (const RegistryId id = ownRegistry(parent); id != kWindowRegistry) setRegistry(scratch, id);
}

void adoptRegistry(Node* node, const Document* from, const Document* to) {
    if (!g_inUse) return;
    auto* root = dynamic_cast<ShadowRoot*>(node);
    auto* el = root ? nullptr : dynamic_cast<Element*>(node);
    if (!root && (!el || el->nodeType() != NodeType::Element)) return;

    const RegistryId had = root ? root->options().registry : RegistrySlot::get(el);
    if (isScopedRegistry(had)) {
        noteUse(had, to);
        return;
    }
    if (inEffect(had, from) == kWindowRegistry) return;  // the next window's
    RegistryId now = kWindowRegistry;
    if (root) {
        if (root->options().keepNullRegistry) now = kNullRegistry;
        root->options().registry = now;
        return;
    }
    // One without a registry follows what it is in, which was adopted before
    // it, unless that has a scoped one.
    if (ownRegistry(node->parentNode()) != kWindowRegistry) now = kNullRegistry;
    RegistrySlot::set(el, now);
}

void initializeRegistry(Node* root, RegistryId id) {
    const bool inert = inTemplateContent(root);
    std::vector<Node*> stack{root};
    while (!stack.empty()) {
        Node* node = stack.back();
        stack.pop_back();
        if (auto* shadow = dynamic_cast<ShadowRoot*>(node)) {
            if (inert || registryOf(shadow) == kNullRegistry) {
                if (!isScopedRegistry(shadow->options().registry)) setRegistry(shadow, id);
            }
        } else if (node->nodeType() == NodeType::Element) {
            auto* el = static_cast<Element*>(node);
            if (!isScopedRegistry(RegistrySlot::get(el)) && (inert || registryOf(el) == kNullRegistry))
                setRegistry(el, id);
        }
        for (Node* kid : node->childNodes()) stack.push_back(kid);
    }
}

std::vector<Document*> documentsOfRegistry(RegistryId id) {
    std::vector<Document*> out;
    const auto it = documentsUsed().find(id);
    if (it == documentsUsed().end()) return out;
    std::erase_if(it->second, [](const Document* d) { return !Document::isLiveDocument(d); });
    for (const Document* d : it->second) out.push_back(const_cast<Document*>(d));
    return out;
}

void cloneRegistry(const Element* from, Element* copy) {
    if (!g_inUse && !t_import) return;
    RegistryId id = RegistrySlot::get(from);
    if (t_import && !isScopedRegistry(id) && (t_import->inert_ || registryOf(from) == kNullRegistry))
        id = t_import->fallback_;
    if (id != kWindowRegistry) setRegistry(copy, id);
}

ImportRegistry::ImportRegistry(const Node* root, RegistryId fallback)
    : fallback_(fallback), inert_(inTemplateContent(root)), outer_(t_import) {
    t_import = this;
}
ImportRegistry::~ImportRegistry() { t_import = outer_; }

ImportRegistryPause::ImportRegistryPause() : paused_(t_import) { t_import = nullptr; }
ImportRegistryPause::~ImportRegistryPause() { t_import = paused_; }

bool serializesRegistry(const Element* el) {
    if (!g_inUse || el->ns() != Element::Namespace::HTML) return false;
    const RegistryId own = registryOf(el);
    if (own == kWindowRegistry || el->hasAttribute("customelementregistry")) return false;
    RegistryId around = kWindowRegistry;
    if (!registryAround(el->parentNode(), around) && el->document()) around = registryOf(el->document());
    return own != around;
}

bool serializesRegistry(const ShadowRoot* root) {
    if (!g_inUse) return false;
    const RegistryId own = registryOf(root);
    if (own == kWindowRegistry) return false;
    const Document* doc = documentOf(root);
    return own != kNullRegistry || !doc || registryOf(doc) != kNullRegistry;
}

} // namespace bro::dom
