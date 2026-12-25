#pragma once

// What a PDF file is made of: its objects, and the parser that reads them out
// of a file's body, an object stream or a page's contents.

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace bro::pdf::read {

using Bytes = std::vector<uint8_t>;

struct Ref {
    int num = 0, gen = 0;
    bool operator==(const Ref&) const = default;
};

class Dict;
struct StreamBody;

/// Immutable, and cheap to copy: what is in it is shared.
class Object {
public:
    /// Keyword is a bare word (`obj`, an operator); End is where the bytes stop.
    enum class Kind : uint8_t { Null, Bool, Int, Real, String, Name, Array, Dict, Stream, Ref, Keyword, End };

    Object() = default;
    static Object ofBool(bool v);
    static Object ofInt(int64_t v);
    static Object ofReal(double v);
    static Object ofText(Kind kind, std::string text);   // String, Name or Keyword
    static Object ofRef(int num, int gen);
    static Object ofArray(std::vector<Object> items);
    static Object ofDict(read::Dict dict);
    static Object ofStream(StreamBody body);
    static Object end();

    Kind kind() const { return kind_; }
    bool isNull() const { return kind_ == Kind::Null; }
    bool isNumber() const { return kind_ == Kind::Int || kind_ == Kind::Real; }
    bool isInt() const { return kind_ == Kind::Int; }
    bool isString() const { return kind_ == Kind::String; }
    bool isName() const { return kind_ == Kind::Name; }
    bool isName(std::string_view n) const { return kind_ == Kind::Name && text() == n; }
    bool isKeyword(std::string_view n) const { return kind_ == Kind::Keyword && text() == n; }
    bool isArray() const { return kind_ == Kind::Array; }
    bool isDict() const { return kind_ == Kind::Dict; }
    bool isStream() const { return kind_ == Kind::Stream; }
    bool isRef() const { return kind_ == Kind::Ref; }

    // Each gives an empty value of its kind where the object is of another.
    double number(double other = 0) const;                // always finite
    int integer(int other = 0) const;                     // held to an int
    bool boolean(bool other = false) const;
    const std::string& text() const;                      // of a String, Name or Keyword
    const std::vector<Object>& items() const;
    const read::Dict& dict() const;                       // a Stream's too
    const StreamBody* stream() const;
    Ref ref() const;

private:
    Kind kind_ = Kind::Null;
    int gen_ = 0;
    double num_ = 0;
    std::shared_ptr<const void> p_;
};

class Dict {
public:
    /// The value as written (a Ref is not followed), or null.
    const Object& operator[](std::string_view key) const;
    bool has(std::string_view key) const { return !(*this)[key].isNull(); }
    const std::vector<std::pair<std::string, Object>>& entries() const { return entries_; }
    bool empty() const { return entries_.empty(); }

    void add(std::string key, Object value) { entries_.emplace_back(std::move(key), std::move(value)); }
    /// After the last add(): of two values for a key the later holds.
    void settle();

private:
    std::vector<std::pair<std::string, Object>> entries_;   // by key
};

/// A stream as it lies in the file: still encoded, and encrypted when `sealed`.
struct StreamBody {
    Dict dict;
    const uint8_t* data = nullptr;
    size_t size = 0;
    std::shared_ptr<const Bytes> own;   // keeps `data`, when that is not the file's
    Ref id;
    bool sealed = false;
};

/// Reads objects one after another. Anything goes: what is malformed comes out
/// as the nearest thing it could be, and `at` always moves on.
class Parser {
public:
    Parser(const uint8_t* data, size_t size, size_t at = 0, bool refs = true)
        : at(at), data_(data), size_(size), refs_(refs) {}

    Object next() { return read(0); }
    void skipSpace();

    size_t at;

private:
    Object read(int depth);
    Object number();
    Object literal();
    Object hex();
    Object name();
    bool reference(int num, Object& out);

    const uint8_t* data_;
    size_t size_;
    bool refs_;   // "1 0 R" is a reference
};

bool isSpace(int c);
bool isDelimiter(int c);

// ---- Text ------------------------------------------------------------------

void appendUtf8(std::string& out, char32_t c);
std::u32string fromUtf8(std::string_view s);
/// A text string (of the information dictionary, an outline, a form): UTF-16,
/// UTF-8 or PDFDocEncoding, as UTF-8.
std::string textString(const std::string& s);
/// A case folded for comparing: Latin, Greek and Cyrillic.
char32_t foldCase(char32_t c);

} // namespace bro::pdf::read
