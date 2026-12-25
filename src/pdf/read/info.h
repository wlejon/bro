#pragma once

// What a document says of itself: its information, outline, links and forms.

#include "pdf/read/document.h"

#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace bro::pdf::read {

struct Destination {
    int page = -1;                  // from 0
    std::optional<float> x, y;      // points from the upright page's top left
};

struct OutlineItem {
    std::string title;
    int depth = 0;                  // 0 for the outermost
    bool open = false, bold = false, italic = false;
    Destination to;
    std::string url;
};

struct Link {
    gfx::Rect box;
    Destination to;
    std::string url;
};

struct Field {
    std::string name;               // in full: "address.city"
    std::string label;              // what is told to the user
    std::string type;               // "text", "checkbox", "radio", "button", "choice" or "signature"
    std::vector<std::string> value; // several for a choice of many
    std::vector<std::pair<std::string, std::string>> options;   // what is stored, what is shown
    bool readOnly = false, required = false, multiline = false, checked = false, signedAlready = false;
    int maxLength = 0;
    int page = -1;
    gfx::Rect box;
};

/// "D:20240131120000+01'00'" as "2024-01-31T12:00:00+01:00".
std::string isoDate(const std::string& s);
/// "Title", "Author" and the rest, dates as ISO 8601.
std::vector<std::pair<std::string, std::string>> information(Document& doc);
std::vector<OutlineItem> outline(Document& doc);
std::vector<Link> links(Document& doc, int page);
std::vector<Field> fields(Document& doc);
/// A destination as an array that begins with its page, whether it is one
/// already, a name for one, or an action that goes there; else null.
Object explicitDestination(Document& doc, const Object& from);
/// The page's own number ("iv", "A-3"), or "".
std::string pageLabel(Document& doc, int page);

} // namespace bro::pdf::read
