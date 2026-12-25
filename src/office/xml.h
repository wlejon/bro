#pragma once

// A strict, small XML 1.0 reader for package parts. It refuses a DOCTYPE, so
// there are no entities but the five predefined ones and character references
// and nothing to expand, and it refuses what is not well formed.

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace bro::office {

struct XmlAttr {
    std::string_view name;  // as written, prefix and all
    std::string_view raw;   // before references are replaced
};

/// A name without its prefix.
inline std::string_view xmlLocal(std::string_view name) {
    const size_t colon = name.find(':');
    return colon == std::string_view::npos ? name : name.substr(colon + 1);
}

/// `raw` with its references replaced; in an attribute, line ends and tabs
/// become spaces. The reader has checked them, so this cannot fail.
std::string xmlDecode(std::string_view raw, bool attribute = false);

/// The bytes of a part as UTF-8 text: a byte order mark dropped, UTF-16
/// converted.
std::string xmlText(std::vector<uint8_t> bytes);

/// Appends `text` escaped for an element's text or a double-quoted attribute.
/// Characters XML cannot hold are left out.
void xmlEscape(std::string& out, std::string_view text);

class XmlReader {
public:
    enum class Event : uint8_t { Start, End, Text, Eof, Error };

    /// `doc` stays alive while the reader is used.
    explicit XmlReader(std::string_view doc) : doc_(doc) {}

    /// The next event; an empty element gives Start and then End. Comments and
    /// processing instructions are passed over.
    Event next();

    std::string_view name() const { return name_; }
    std::string_view local() const { return xmlLocal(name_); }
    /// Text as written; `text()` has its references replaced (none in CDATA).
    std::string_view rawText() const { return text_; }
    std::string text() const { return cdata_ ? std::string(text_) : xmlDecode(text_); }
    void appendText(std::string& out) const;
    const std::vector<XmlAttr>& attrs() const { return attrs_; }
    /// An attribute's raw value by its name without a prefix; null data when absent.
    std::string_view attr(std::string_view local) const;
    size_t depth() const { return open_.size(); }
    /// Where the last event began and ended in the document.
    size_t from() const { return from_; }
    size_t to() const { return at_; }
    const std::string& error() const { return error_; }

private:
    Event fail(const char* why);
    Event startTag();
    bool checkReferences(std::string_view s);
    void skipSpace();
    std::string_view readName();

    std::string_view doc_;
    size_t at_ = 0;
    size_t from_ = 0;
    std::string_view name_;
    std::string_view text_;
    std::vector<XmlAttr> attrs_;
    std::vector<std::string_view> open_;
    std::string error_;
    bool cdata_ = false;
    bool selfClosed_ = false;
    bool hadRoot_ = false;
    bool failed_ = false;
};

/// The prefix the script modules know a namespace by ("w", "a", ... ; "" for
/// the ones with none, such as the spreadsheet's), or null for an unknown one.
/// The strict format's namespaces answer as the usual ones.
const char* xmlKnownPrefix(std::string_view uri);

}  // namespace bro::office
