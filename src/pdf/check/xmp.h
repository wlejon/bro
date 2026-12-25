#pragma once

// XMP metadata, as far as it is asked about here: its simple properties and the
// schemas it describes.

#include <map>
#include <set>
#include <string>
#include <string_view>

namespace bro::pdf::check {

struct Xmp {
    std::map<std::string, std::string> properties;   // by "namespace name"; of a list, its first item
    std::set<std::string> spaces;                    // of all the properties
    std::set<std::string> described;                 // those an extension schema is for

    /// "" where it is not there.
    const std::string& of(std::string_view space, std::string_view name) const;
};

inline constexpr std::string_view kDublinCore = "http://purl.org/dc/elements/1.1/";
inline constexpr std::string_view kArchiveId = "http://www.aiim.org/pdfa/ns/id/";
inline constexpr std::string_view kAccessId = "http://www.aiim.org/pdfua/ns/id/";

/// False with `why` when it is not well-formed XML with RDF in it.
bool readXmp(std::string_view text, Xmp& out, std::string& why);

/// Whether a schema is one of those XMP and PDF/A-2 define.
bool isKnownSchema(const std::string& space);

} // namespace bro::pdf::check
