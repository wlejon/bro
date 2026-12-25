#pragma once
// The bytes of a page as text: which encoding they are in, and the UTF-8 of
// them, which is what the parsers read.

#include <string>
#include <string_view>

namespace bro::engine {

struct PageText {
    std::string text;                  // UTF-8, without a byte order mark
    std::string encoding = "UTF-8";    // its name (document.characterSet)
};

/// Decodes a page. Its encoding is, in this order, its byte order mark's,
/// `charset`'s (what its Content-Type says, "" for nothing), what it says
/// itself (an HTML page's <meta charset> or <meta http-equiv> in its first
/// 1024 bytes, an XML page's declaration), or UTF-8.
PageText decodePage(std::string_view bytes, std::string_view charset, bool xml);

/// The charset parameter of a MIME type, "" for none.
std::string charsetOfMimeType(std::string_view type);

}  // namespace bro::engine
