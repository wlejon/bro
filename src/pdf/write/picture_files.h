#pragma once

#include "pdf/write/images.h"

#include <functional>

namespace bro::dom { class Document; class Element; }

namespace bro::pdf::write {

/// Finds the JPEG file behind a decoded picture `doc` (and the documents its
/// frames show) draws: an <img>'s, or one its styles name. Good while `doc` is.
PictureFiles pictureFilesOf(dom::Document& doc, std::function<dom::Document*(dom::Element*)> frameDocument);

} // namespace bro::pdf::write
