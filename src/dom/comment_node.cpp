#include "dom/comment_node.h"
#include "dom/document.h"
#include <algorithm>

namespace bro::dom {

CommentNode::CommentNode(const std::string& data)
    : data_(data)
{
}

// The edit every mutator is: live ranges move with it, and a mutation
// observer is told the text there was.
void CommentNode::edit(size_t offset, size_t count, const std::string& data) {
    if (offset > data_.size()) return;
    count = std::min(count, data_.size() - offset);
    Document* doc = document();
    const bool observed = doc && doc->hasMutationObservers();
    const std::string old = observed ? data_ : std::string();
    data_.replace(offset, count, data);
    if (!doc) return;
    doc->notifyTextDataChanged(this, static_cast<int>(offset), static_cast<int>(count),
                               static_cast<int>(data.size()));
    if (!observed) return;
    Document::MutationNotice notice;
    notice.kind = Document::MutationNotice::Kind::CharacterData;
    notice.target = this;
    notice.oldValue = &old;
    doc->notifyMutation(notice);
}

void CommentNode::setData(const std::string& text) { edit(0, data_.size(), text); }

std::string CommentNode::substringData(size_t offset, size_t count) const {
    if (offset > data_.size()) return {};
    return data_.substr(offset, count);
}

void CommentNode::appendData(const std::string& data) { edit(data_.size(), 0, data); }

void CommentNode::insertData(size_t offset, const std::string& data) {
    edit(std::min(offset, data_.size()), 0, data);
}

void CommentNode::deleteData(size_t offset, size_t count) { edit(offset, count, {}); }

void CommentNode::replaceData(size_t offset, size_t count, const std::string& data) {
    edit(offset, count, data);
}

} // namespace bro::dom
