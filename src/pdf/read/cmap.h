#pragma once

// Character maps: from the bytes of a string to character codes and to CIDs,
// or (ToUnicode) to text.

#include "pdf/read/document.h"

#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

namespace bro::pdf::read {

class CMap {
public:
    /// A name of a predefined one or a stream. Null for a name whose table is
    /// not known; the Unicode ones (UniJIS-UTF16-H and the like) are, as far as
    /// codes and text go: `unicode` says that a code is its character.
    static std::shared_ptr<const CMap> load(Document& doc, const Object& o, int depth = 0);

    /// The next code of `s` from `at`, which moves on, and its length in bytes.
    uint32_t next(const std::string& s, size_t& at, int& length) const;
    /// The CID of a code; the code itself where a `unicode` one has none.
    uint32_t cid(uint32_t code, int length) const;
    /// ToUnicode's text for a code, or null.
    const std::u32string* text(uint32_t code) const;

    bool vertical = false;
    bool identity = false;
    enum class Unicode : uint8_t { No, Utf16, Utf32, Utf8 } unicode = Unicode::No;
    /// The character of a code of a `unicode` one.
    char32_t charOf(uint32_t code, int length) const;

private:
    struct Space {
        int length;
        uint32_t low, high;
    };
    struct Range {
        uint32_t low, high, cid;
    };
    void read(Document& doc, const Bytes& b, int depth);

    std::vector<Space> spaces_;
    std::vector<Range> ranges_;    // by low, the last given of equal ones
    std::unordered_map<uint32_t, std::u32string> texts_;
    std::shared_ptr<const CMap> base_;
};

} // namespace bro::pdf::read
