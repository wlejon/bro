#pragma once

// Taking what is under an area out of a page, not only from sight: characters
// leave the text, pixels the pictures and shapes their paths, wherever they are
// written (forms, masks, patterns that show once, annotations, form fields).

#include "pdf/edit/objects.h"

#include <optional>
#include <vector>

namespace bro::pdf::edit {

struct Removed {
    int characters = 0, pictures = 0, shapes = 0, annotations = 0;
};

/// `boxes` are points from the upright page's top left. They are filled with
/// `cover`, or left as empty paper. An annotation or a field that reaches into
/// one goes whole, a field with its value. Nothing of the page is changed when
/// this throws Refused.
///
/// The document has to be saved as a new file with SaveOptions::scrub.
Removed redact(Document& doc, int page, const std::vector<gfx::Rect>& boxes, const std::optional<gfx::Color>& cover);

} // namespace bro::pdf::edit
