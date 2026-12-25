#pragma once

// A document, with what was changed in it, as the bytes of a file.

#include "pdf/edit/objects.h"

#include <optional>
#include <string>

namespace bro::pdf::edit {

struct SaveOptions {
    /// The file as it was with the changes behind it, which leaves its
    /// signatures as good as they are; else a file of its own, with nothing in
    /// it that the document does not lead to (and no signatures: they would not
    /// hold).
    bool incremental = false;
    /// Encrypted anew, with these; without, as the file was. Both empty: not at all.
    std::optional<std::string> password, ownerPassword;
    int permissions = -4;       // PDF's bits
    /// What stands for the text of the page elsewhere (alternatives, for
    /// readers aloud) is left out: something was redacted.
    bool scrub = false;
    /// Of an addition: the number of an object, and where it is to be told that
    /// one begins in the file.
    int watch = 0;
    size_t* watched = nullptr;
};

/// Throws Refused.
std::string save(Document& doc, const SaveOptions& options);

/// The object as a file or a page's contents have it, references as they are.
void append(std::string& out, const Object& o);

} // namespace bro::pdf::edit
