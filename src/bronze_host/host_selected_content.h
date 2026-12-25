#pragma once

// <selectedcontent> (HTML 4.10.7 and 4.10.10): the copy of the selected option
// a select shows, made here when dom/selected_content.h says it may be out of
// date and when an insertion brings an option or a <selectedcontent>.

#include <cstdint>
#include <vector>

namespace bro::dom {
class Element;
class Node;
}  // namespace bro::dom
namespace bro::engine {
class Engine;
}

namespace bro::bronze_host {

void installSelectedContent(engine::Engine& engine);

// `el`, an option or a <selectedcontent>, has come into the document and the
// call that put it there is otherwise done.
void selectedContentConnected(dom::Element* el);
// The same for all of them that markup brought under `root`, which is those
// not in what selectedContentIds() answered before.
std::vector<uint32_t> selectedContentIds(dom::Node* root);
void selectedContentParsed(dom::Node* root, const std::vector<uint32_t>& before);
// moveBefore moved `el`.
void selectedContentMoved(dom::Element* el);

}  // namespace bro::bronze_host
