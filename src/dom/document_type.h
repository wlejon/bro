#pragma once
#include "dom/node.h"
#include <string>

namespace bro::dom {

// A document type node (DOM §4.6): `<!DOCTYPE html>`, or one made by
// DOMImplementation.createDocumentType. A document holds at most one, before
// its document element (Document::doctype); like the document element it has
// no parentNode in this tree, and the host answers the document as its parent.
class DocumentType : public Node {
public:
    DocumentType(std::string name, std::string publicId, std::string systemId)
        : name_(std::move(name)), publicId_(std::move(publicId)), systemId_(std::move(systemId)) {}
    ~DocumentType() override = default;

    NodeType nodeType() const override { return NodeType::DocumentType; }
    std::string nodeName() const override { return name_; }

    const std::string& name() const { return name_; }
    const std::string& publicId() const { return publicId_; }
    const std::string& systemId() const { return systemId_; }

private:
    std::string name_;
    std::string publicId_;
    std::string systemId_;
};

// The document as a node (Document::documentNode). Its children are the
// document's, whose parentNode() stays null, so no walk up the tree the
// engine makes ends here.
class DocumentNode : public Node {
public:
    explicit DocumentNode(Document* doc) { document_ = doc; }

    NodeType nodeType() const override { return NodeType::Document; }
    std::string nodeName() const override { return "#document"; }

    std::vector<Node*>& editChildren() { return children_.edit(); }
};

// parentNode(), and above a document's own child the document's node.
Node* treeParent(const Node* n);

} // namespace bro::dom
