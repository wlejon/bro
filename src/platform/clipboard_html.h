#pragma once
// text/html as each system's programs pass it to one another, on the clipboard
// and in a drag. Pure: no system calls.

#include <cstdint>
#include <string>
#include <vector>

namespace bro::platform {

/// Markup as Windows' "HTML Format": a header of byte offsets, then a document
/// round the fragment.
std::string htmlFormatOf(const std::string& fragment);

/// The markup of an "HTML Format" block: what its header says the fragment is,
/// else all that follows the header.
std::string htmlFormatFragment(const std::vector<uint8_t>& block);

/// Markup as it is offered on macOS and Linux, where a reader takes the
/// encoding from the markup itself and may otherwise take Latin-1.
std::string markupOffered(const std::string& fragment);

/// Offered markup as UTF-8 without markupOffered's prefix: some Linux
/// programs offer UTF-16, and a NUL may end it.
std::string markupReceived(const std::vector<uint8_t>& bytes);

}  // namespace bro::platform
