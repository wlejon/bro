#pragma once

// What an <embed> or <object> shows: a sub-document in a frame of its own
// (engine/iframe.h), as an <iframe> does, when its source is one bro can
// show; else an <object>'s children, its fallback.

#include <string>
#include <string_view>

namespace bro::dom {

class Element;

// An <embed> or <object>, HTML's.
bool isEmbedTag(std::string_view tag);

// A file by whose name it is a raster image (.png, .jpg, ...).
bool isImagePath(std::string_view path);

// Something about `el` that decides what it shows was written: `name` is one
// of an <embed>'s, <object>'s or frame's source attributes. Its children are
// laid out, and its frame looked at, again.
void noteEmbedAttribute(Element* el, std::string_view name);

// `el` is in the fallback of an <object> that shows its data, or in an
// <audio> or <video>: it loads nothing.
bool insideShownObject(const Element* el);

}  // namespace bro::dom
