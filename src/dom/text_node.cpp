#include "dom/text_node.h"
#include "dom/document.h"
#include "dom/element.h"
#include <algorithm>

namespace bro::dom {

// Walk up to find the owning Document so mutations can update live ranges.
static Document* ownerDoc(Node* node) {
    for (Node* n = node; n; n = n->parentNode()) {
        if (n->document()) return n->document();
    }
    return nullptr;
}

// Fires a CharacterData notice when it goes out of scope. All five mutators
// below already funnel their range bookkeeping through notifyTextDataChanged,
// but a mutation record's oldValue is the WHOLE previous string, which that
// call's (offset, count, newLen) cannot reconstruct — so the old data is
// copied here, before the edit, and only when someone is observing.
namespace {
struct CharacterDataNoticeGuard {
    Document* doc = nullptr;
    Node* node = nullptr;
    std::string oldValue;

    CharacterDataNoticeGuard(Node* n, const std::string& current) : node(n) {
        Document* d = ownerDoc(n);
        if (!d || !d->hasMutationObservers()) return;
        doc = d;
        oldValue = current;
    }
    ~CharacterDataNoticeGuard() {
        if (!doc) return;
        Document::MutationNotice notice;
        notice.kind = Document::MutationNotice::Kind::CharacterData;
        notice.target = node;
        notice.oldValue = &oldValue;
        doc->notifyMutation(notice);
    }
};
}  // namespace

TextNode::TextNode(const std::string& data)
    : data_(data)
{
}

// The element this text is laid out and painted in: its parent, or the host
// of the shadow root it is a direct child of.
static Element* paintingElement(Node* node) {
    Node* p = node->parentNode();
    if (p && p->nodeType() == NodeType::DocumentFragment) {
        auto* sr = dynamic_cast<ShadowRoot*>(p);
        p = sr ? static_cast<Node*>(sr->host()) : nullptr;
    }
    return p && p->nodeType() == NodeType::Element ? static_cast<Element*>(p) : nullptr;
}

// The element round the slot this text is shown in, when it is a shadow host's
// child: it is laid out there and not in the host.
static Element* slotHolder(Node* node) {
    Node* p = node->parentNode();
    if (!p || p->nodeType() != NodeType::Element) return nullptr;
    ShadowRoot* root = static_cast<Element*>(p)->shadowRoot();
    Element* slot = root ? root->assignedSlot(node) : nullptr;
    return slot ? slot->layoutParent() : nullptr;
}

void TextNode::setLayoutBox(const htmlayout::layout::LayoutBox& box) {
    if (paintGeometryDiffers(layoutBox_, box)) {
        if (Element* e = paintingElement(this)) e->notePaintChanged();
        if (Element* e = slotHolder(this)) e->notePaintChanged();
    }
    layoutBox_ = box;
}

// The text changed: the element it is in lays it out again (and paints it).
// Going empty or not can also change what :empty matches, so that restyles.
void TextNode::noteDataChanged(bool wasEmpty) {
    Element* e = paintingElement(this);
    if (!e) return;
    if (e->tagName() == "STYLE") {
        if (Document* doc = e->document()) {
            doc->markStyleElementChanged();
            doc->forgetSheetEdit(e);
        }
    }
    if (Element* holder = slotHolder(this)) holder->markLayoutDirty();
    if (wasEmpty != data_.empty()) {
        e->markDirty();
        if (Document* doc = e->document()) {
            doc->invalidateHasAround(e, /*includeSelf=*/false);
            if (doc->siblingQualifiers()) e->markLaterSiblingsDirty();
        }
        return;
    }
    e->markLayoutDirty();
    if (Document* doc = e->document()) doc->markElementDirty();
}

void TextNode::setData(const std::string& text) {
    CharacterDataNoticeGuard notice(this, data_);
    int oldLen = static_cast<int>(data_.size());
    int newLen = static_cast<int>(text.size());
    const bool wasEmpty = data_.empty();
    data_ = text;
    if (auto* doc = ownerDoc(this))
        doc->notifyTextDataChanged(this, 0, oldLen, newLen);
    noteDataChanged(wasEmpty);
}

std::string TextNode::substringData(size_t offset, size_t count) const {
    if (offset > data_.size()) return {};
    return data_.substr(offset, count);
}

void TextNode::appendData(const std::string& data) {
    CharacterDataNoticeGuard notice(this, data_);
    int before = static_cast<int>(data_.size());
    const bool wasEmpty = data_.empty();
    data_ += data;
    if (auto* doc = ownerDoc(this))
        doc->notifyTextDataChanged(this, before, 0, static_cast<int>(data.size()));
    noteDataChanged(wasEmpty);
}

void TextNode::insertData(size_t offset, const std::string& data) {
    CharacterDataNoticeGuard notice(this, data_);
    if (offset > data_.size()) offset = data_.size();
    const bool wasEmpty = data_.empty();
    data_.insert(offset, data);
    if (auto* doc = ownerDoc(this))
        doc->notifyTextDataChanged(this, static_cast<int>(offset), 0,
                                   static_cast<int>(data.size()));
    noteDataChanged(wasEmpty);
}

void TextNode::deleteData(size_t offset, size_t count) {
    if (offset > data_.size()) return;
    // After the refusal, not before: a call that changes nothing must not
    // report that it did.
    CharacterDataNoticeGuard notice(this, data_);
    size_t actual = std::min(count, data_.size() - offset);
    const bool wasEmpty = data_.empty();
    data_.erase(offset, actual);
    if (auto* doc = ownerDoc(this))
        doc->notifyTextDataChanged(this, static_cast<int>(offset),
                                   static_cast<int>(actual), 0);
    noteDataChanged(wasEmpty);
}

void TextNode::replaceData(size_t offset, size_t count, const std::string& data) {
    if (offset > data_.size()) return;
    // After the refusal, not before: a call that changes nothing must not
    // report that it did.
    CharacterDataNoticeGuard notice(this, data_);
    size_t eraseCount = std::min(count, data_.size() - offset);
    const bool wasEmpty = data_.empty();
    data_.erase(offset, eraseCount);
    data_.insert(offset, data);
    if (auto* doc = ownerDoc(this))
        doc->notifyTextDataChanged(this, static_cast<int>(offset),
                                   static_cast<int>(eraseCount),
                                   static_cast<int>(data.size()));
    noteDataChanged(wasEmpty);
}

TextNode* TextNode::splitText(size_t offset) {
    if (offset > data_.size()) offset = data_.size();
    std::string tail = data_.substr(offset);
    const bool wasEmpty = data_.empty();
    data_ = data_.substr(0, offset);
    noteDataChanged(wasEmpty);
    auto* newNode = new TextNode(tail);
    if (auto* doc = ownerDoc(this))
        doc->notifyTextSplit(this, static_cast<int>(offset), newNode);
    // Caller is responsible for inserting into tree and taking ownership
    return newNode;
}

} // namespace bro::dom
