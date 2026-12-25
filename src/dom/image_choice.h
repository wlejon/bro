#pragma once

// Which of its sources an <img> shows (src, srcset and sizes, or a <source> of
// the <picture> it is in), as the element keeps it, and the word to the image
// loader that something it is chosen by has changed (layout/image_loading.h).

#include <string>

namespace bro::dom {

class Element;
class Node;

struct ImageChoice {
    double density = 1.0;     // of the source it shows: image pixels to a CSS px
    bool due = false;         // something changed: choose again at the checkpoint
    bool deferred = false;    // loading=lazy, and not near the viewport yet
    bool watched = false;     // the choice depends on the viewport
    bool sized = false;       // the size attributes are the <source>'s:
    float width = -1.0f;      //   -1 without the attribute
    float height = -1.0f;
};

inline const ImageChoice kNoImageChoice;

// Called in the middle of the change, with the <img>: look at the tree later.
using ImageNotice = void (*)(Element* img);
void setImageNotice(ImageNotice notice);

// An <input type=image>. It shows its `src`, loaded as an <img>'s is.
bool isImageButton(const Element* el);

// `node` came into `parent`, or is about to leave it.
void noteImageNode(Node* node, Node* parent);

// Whether an attribute of `el` has a say in what an <img> shows.
bool isImageAttribute(const Element* el, const std::string& name);
// Such an attribute was `old` and is `now` (null: absent).
void noteImageAttribute(Element* el, const std::string& name, const std::string* old, const std::string* now);

}  // namespace bro::dom
