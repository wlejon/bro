#pragma once

// The nodes with no place of their own in the engine, which lays out and
// paints neither differently from what they extend: a processing instruction
// is a comment, a CDATA section is text. nodeType() answers so; domType(),
// what `node.nodeType` is to a script, tells them apart.

#include "dom/comment_node.h"
#include "dom/text_node.h"

#include <string>
#include <utility>

namespace bro::dom {

inline constexpr int kCDataSectionType = 4;
inline constexpr int kProcessingInstructionType = 7;

class ProcessingInstruction : public CommentNode {
public:
    ProcessingInstruction(std::string target, const std::string& data)
        : CommentNode(data), target_(std::move(target)) {}

    int domType() const override { return kProcessingInstructionType; }
    std::string nodeName() const override { return target_; }
    const std::string& target() const { return target_; }

private:
    std::string target_;
};

class CDataSection : public TextNode {
public:
    explicit CDataSection(const std::string& data) : TextNode(data) {}

    int domType() const override { return kCDataSectionType; }
    std::string nodeName() const override { return "#cdata-section"; }
};

inline constexpr int kAttributeType = 2;

// What holds a Range's boundary on an Attr, which is a script object
// (js/attr.js) and no node here: a node without children, data or a tree.
class AttrStandIn : public CommentNode {
public:
    AttrStandIn() : CommentNode(std::string()) {}

    int domType() const override { return kAttributeType; }
    std::string nodeName() const override { return "#attribute"; }
};

inline bool isAttrStandIn(const Node* n) { return n && n->domType() == kAttributeType; }
inline bool isProcessingInstruction(const Node* n) { return n && n->domType() == kProcessingInstructionType; }
inline bool isCDataSection(const Node* n) { return n && n->domType() == kCDataSectionType; }

} // namespace bro::dom
