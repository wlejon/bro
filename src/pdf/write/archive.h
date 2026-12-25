#pragma once

// What a PDF says about itself for keeping (PDF/A-2, ISO 19005-2): its
// information as XMP, and the colour space its numbers are in.

#include <string>

namespace bro::pdf::write {

class Doc;
struct PrintOptions;

/// The XMP metadata stream's object. `conformance` is PDF/A-2's level ('A',
/// 'B' or 'U'), or 0 for a file that claims none; `accessible` claims PDF/UA-1.
int addMetadata(Doc& doc, const PrintOptions& options, const std::string& title, char conformance, bool accessible);

/// An output intent's dictionary: sRGB, with its profile.
std::string outputIntent(Doc& doc);

/// The ICC profile of sRGB (version 2, a display's).
std::string srgbProfile();

} // namespace bro::pdf::write
