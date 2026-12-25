#pragma once

// The bytes of a PDF: numbered objects, streams and the table that finds them.
// The same objects in the same order make the same file, its ID included.

#include <cstdint>
#include <initializer_list>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace bro::pdf::write {

/// A number as PDF writes one: no exponent, no needless zeros.
std::string num(double v, int decimals = 3);
/// "a b c ..." of several, each followed by a space.
void putNums(std::string& out, std::initializer_list<double> v, int decimals = 3);
/// (text) with what must be escaped escaped.
std::string literal(std::string_view bytes);
std::string hexString(std::string_view bytes);
/// A text string: PDFDocEncoding where ASCII will do, else UTF-16 with its mark.
std::string textString(std::string_view utf8);
/// /Name with what a name may not hold as #xx.
std::string name(std::string_view text);
/// UTF-16BE of `utf8`, no byte order mark. Malformed bytes become U+FFFD.
std::string utf16be(std::string_view utf8);
std::string utf8Of(char32_t c);

/// Deflated, with zlib's header: FlateDecode's input.
std::string deflate(std::string_view bytes);
uint64_t hash64(std::string_view bytes, uint64_t seed = 0xcbf29ce484222325ull);

class Doc {
public:
    /// A number for an object written later.
    int reserve();
    void set(int id, std::string body);
    int add(std::string body);
    /// `dict` is what the stream's dictionary holds besides its length (and
    /// filter, when it is deflated here, which it is only if that saves room).
    void setStream(int id, std::string_view dict, std::string_view data, bool compress = true);
    int addStream(std::string_view dict, std::string_view data, bool compress = true);

    static std::string ref(int id) { return std::to_string(id) + " 0 R"; }

    /// The file. Every reserved object must have been set.
    std::string finish(int catalog, int info);

private:
    std::vector<std::string> bodies_;   // object n is bodies_[n - 1]
};

} // namespace bro::pdf::write
