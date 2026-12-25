#pragma once

// Filling in a form: the values, and what each field shows for its own.

#include "pdf/edit/objects.h"

#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace bro::pdf::edit {

struct FieldValue {
    std::vector<std::string> text;   // none: emptied; several, for a choice of many
    std::optional<bool> on;          // of a checkbox
};

/// Throws Refused at a name there is none of and a value a field cannot have,
/// before anything is changed.
void fill(Document& doc, const std::vector<std::pair<std::string, FieldValue>>& values);

} // namespace bro::pdf::edit
