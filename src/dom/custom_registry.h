#pragma once

// Which custom element registry an element, a shadow root and a document use
// (DOM "custom element registry"). The registries themselves, with their
// definitions, are the host's; the tree knows each by an id:
//
//   kWindowRegistry   the window's of the node's document, and so none in a
//                     document without a window
//   kNullRegistry     none, until one is initialized on it
//   anything above    a scoped one (`new CustomElementRegistry()`)
//
// What a <template> holds has none either, nor a copy of it (Node::templateCopy)
// until that is put in a tree or adopted. Its elements carry kWindowRegistry
// (inTemplateContent tells them apart), so they are the window's as soon as
// they are moved out.

#include <cstdint>
#include <vector>

namespace bro::dom {

class Document;
class Element;
class Node;
class ShadowRoot;

using RegistryId = uint64_t;
inline constexpr RegistryId kWindowRegistry = 0;
inline constexpr RegistryId kNullRegistry = 1;
inline constexpr bool isScopedRegistry(RegistryId id) { return id > kNullRegistry; }

RegistryId newScopedRegistry();

// Whether anything has been given another registry than its window's.
bool registriesInUse();

// The registry in effect: kWindowRegistry only where there is a window.
RegistryId registryOf(const Element* el);
RegistryId registryOf(const ShadowRoot* root);
RegistryId registryOf(const Document* doc);
bool inTemplateContent(const Node* node);

void setRegistry(Element* el, RegistryId id);
void setRegistry(ShadowRoot* root, RegistryId id);
void setRegistry(Document* doc, RegistryId id);

// What an element the document makes gets, and a shadow root when attachShadow
// is told nothing.
RegistryId documentRegistry(const Document* doc);

// `made` was parsed as (part of) the content of `parent`: it has the parent's,
// or none with a `customelementregistry` attribute.
void inheritRegistry(const Node* parent, Element* made);
// The same for all in a declared shadow root, which was parsed as a template's
// content.
void inheritRegistryWithin(ShadowRoot* root);
// The scratch element markup for `parent` is parsed in takes its place.
void standInForRegistry(const Node* parent, Element* scratch);

// `node` went from `from` to `to`, its parent before it.
void adoptRegistry(Node* node, const Document* from, const Document* to);

// Gives `root` and what is in it (its shadow trees apart) the registry `id`
// where there is none.
void initializeRegistry(Node* root, RegistryId id);

// The documents a scoped registry has been used in, the first first.
std::vector<Document*> documentsOfRegistry(RegistryId id);

// cloneNode's part: the copy has the original's, but within an importNode
// that of the import where the original has none.
void cloneRegistry(const Element* from, Element* copy);
class ImportRegistry {
public:
    ImportRegistry(const Node* root, RegistryId fallback);
    ~ImportRegistry();
    ImportRegistry(const ImportRegistry&) = delete;
    ImportRegistry& operator=(const ImportRegistry&) = delete;

private:
    friend class ImportRegistryPause;
    friend void cloneRegistry(const Element*, Element*);
    RegistryId fallback_;
    bool inert_;  // the originals are a template's
    ImportRegistry* outer_;
};
// Around the copy of a template's content or a shadow tree, which the import's
// registry does not reach.
class ImportRegistryPause {
public:
    ImportRegistryPause();
    ~ImportRegistryPause();
    ImportRegistryPause(const ImportRegistryPause&) = delete;
    ImportRegistryPause& operator=(const ImportRegistryPause&) = delete;

private:
    ImportRegistry* paused_;
};

// Whether markup names it: an HTML element with a scoped registry or none,
// where what is around it has another (`customelementregistry`).
bool serializesRegistry(const Element* el);
// The same of a shadow root (`shadowrootcustomelementregistry`).
bool serializesRegistry(const ShadowRoot* root);

} // namespace bro::dom
