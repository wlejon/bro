// See namespaced_attributes.h.

#include "dom/namespaced_attributes.h"

#include "dom/document.h"
#include "dom/element.h"

#include <memory>
#include <utility>

namespace bro::dom {

namespace {

// Tells the mutation observers and the element's class, once the write is made.
void tell(Element* el, const std::string& ns, const std::string& name, const std::string* old,
          const std::string* now) {
    const std::string local = attributeLocalName(ns, name);
    if (Document* doc = el->document(); doc && doc->hasMutationObservers()) {
        Document::MutationNotice notice;
        notice.kind = Document::MutationNotice::Kind::Attributes;
        notice.target = el;
        notice.attributeName = &local;
        notice.attributeNamespace = &ns;
        notice.oldValue = old;
        doc->notifyMutation(notice);
    }
    el->tellAttributeHook(local, old, now);
}

}  // namespace

std::string impliedAttributeNamespace(const std::string& name) {
    if (name.compare(0, 6, "xlink:") == 0) return "http://www.w3.org/1999/xlink";
    if (name.compare(0, 4, "xml:") == 0) return "http://www.w3.org/XML/1998/namespace";
    if (name == "xmlns" || name.compare(0, 6, "xmlns:") == 0) return "http://www.w3.org/2000/xmlns/";
    return {};
}

std::string attributeLocalName(const std::string& ns, const std::string& name) {
    const size_t colon = ns.empty() ? std::string::npos : name.find(':');
    return colon == std::string::npos ? name : name.substr(colon + 1);
}

std::vector<AttributeEntry> allAttributes(const Element* el) {
    std::vector<AttributeEntry> out;
    const NamespacedAttributes* extra = el->namespacedAttributes();
    size_t next = 0, index = 0;
    const auto takeExtra = [&](size_t upTo) {
        for (; extra && next < extra->list.size() && extra->list[next].before <= upTo; ++next) {
            const NamespacedAttribute& a = extra->list[next];
            out.push_back({a.ns, a.name, a.value});
        }
    };
    for (const auto& [name, value] : el->attributes()) {
        takeExtra(index++);
        out.push_back({impliedAttributeNamespace(name), name, value});
    }
    if (el->hasAttribute("style")) out.push_back({{}, "style", el->style().attributeText()});
    takeExtra(static_cast<size_t>(-1));
    return out;
}

NamespacedAttribute* firstNamespacedAttribute(const Element* el, const std::string& name) {
    NamespacedAttributes* extra = el->namespacedAttributes();
    if (!extra) return nullptr;
    for (NamespacedAttribute& a : extra->list) {
        if (a.name != name) continue;
        if (name == "style") return el->hasAttribute(name) ? nullptr : &a;
        const auto plain = el->attributes().find(name);
        if (plain == el->attributes().end()) return &a;
        return a.before <= static_cast<size_t>(plain - el->attributes().begin()) ? &a : nullptr;
    }
    return nullptr;
}

NamespacedAttribute* findNamespacedAttribute(const Element* el, const std::string& ns, const std::string& local) {
    NamespacedAttributes* extra = el->namespacedAttributes();
    if (!extra) return nullptr;
    for (NamespacedAttribute& a : extra->list)
        if (a.ns == ns && attributeLocalName(a.ns, a.name) == local) return &a;
    return nullptr;
}

void setNamespacedAttribute(Element* el, const std::string& ns, const std::string& name, const std::string& value,
                            bool rename) {
    if (NamespacedAttribute* a = findNamespacedAttribute(el, ns, attributeLocalName(ns, name))) {
        if (rename) a->name = name;
        const std::string old = std::exchange(a->value, value);
        tell(el, ns, name, &old, &value);
        return;
    }
    if (!el->namespacedAttributes()) el->setNamespacedAttributes(std::make_shared<NamespacedAttributes>());
    el->namespacedAttributes()->list.push_back({ns, name, value, el->attributes().size()});
    tell(el, ns, name, nullptr, &value);
}

bool removeNamespacedAttribute(Element* el, const std::string& ns, const std::string& local) {
    const NamespacedAttribute* found = findNamespacedAttribute(el, ns, local);
    if (!found) return false;
    const NamespacedAttribute gone = *found;
    auto& list = el->namespacedAttributes()->list;
    list.erase(list.begin() + (found - list.data()));
    if (list.empty()) el->setNamespacedAttributes(nullptr);
    tell(el, gone.ns, gone.name, &gone.value, nullptr);
    return true;
}

void copyNamespacedAttributes(const Element* from, Element* to) {
    if (const NamespacedAttributes* extra = from->namespacedAttributes())
        to->setNamespacedAttributes(std::make_shared<NamespacedAttributes>(*extra));
}

void noteAttributeErased(Element* el, size_t index) {
    if (NamespacedAttributes* extra = el->namespacedAttributes())
        for (NamespacedAttribute& a : extra->list)
            if (a.before > index) --a.before;
}

}  // namespace bro::dom
