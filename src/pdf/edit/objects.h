#pragma once

// Making objects, changing dictionaries, and taking objects from one document
// to another. What is made goes into the opened document (Document::put), where
// everything that reads it sees it, until save.h writes it to a file.

#include "pdf/read/document.h"

#include <initializer_list>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

namespace bro::pdf::edit {

using read::Dict;
using read::Document;
using read::Object;
using read::Page;
using read::Ref;

/// What cannot be done, thrown with the reason.
struct Refused {
    std::string why;
};

Object nameOf(std::string s);
Object bytesOf(std::string s);                 // a string, as it is
Object textOf(std::string_view utf8);          // a text string
inline Object intOf(int64_t v) { return Object::ofInt(v); }
inline Object realOf(double v) { return Object::ofReal(v); }
inline Object refOf(int num) { return Object::ofRef(num, 0); }
Object arrayOf(std::vector<Object> items);
Object numbersOf(std::initializer_list<double> v);
Object dictOf(std::initializer_list<std::pair<const char*, Object>> entries);
/// `d` with these set; one set to null is taken out.
Dict with(Dict d, std::initializer_list<std::pair<const char*, Object>> entries);
Object withKeys(const Object& dict, std::initializer_list<std::pair<const char*, Object>> entries);
/// Deflated where that saves room. `d` needs no length and no filter.
Object streamOf(Dict d, std::string_view data);
/// The current time as PDF writes it.
Object now();

/// Of a page or a field: what it has itself or from those above it, as written.
Object inherited(Document& doc, const Object& node, std::string_view key);

/// Sets keys of the document's catalog.
void setCatalog(Document& doc, std::initializer_list<std::pair<const char*, Object>> entries);
/// The form, and it written back.
Object formOf(Document& doc);
void setForm(Document& doc, Object form);
/// The page's own dictionary with these set.
void setPage(Document& doc, const Page& page, std::initializer_list<std::pair<const char*, Object>> entries);
/// Of one, three or four numbers (grey, RGB, CMYK); otherwise black, and not `given`.
gfx::Color colourOf(Document& doc, const Object& array, bool& given);
/// What a default appearance ("/Helv 12 Tf 0 g") sets. A size of 0 is one that fits.
struct TextLook {
    std::string font;
    float size = 0;
    gfx::Color color{0, 0, 0, 1};
};
TextLook textLook(Document& doc, const std::string& appearance);
/// Objects by number: one that is written in place where it is used gets one.
int numbered(Document& doc, const Object& o);

/// Copies objects from one document into another, each once, with all they lead
/// to. Pages are left out unless they are among `pages` (by number, to theirs in
/// the other document).
class Importer {
public:
    Importer(Document& from, Document& to) : from_(from), to_(to) {}
    std::unordered_map<int, int> pages;

    /// `o` with its references leading to the copies, which are made as needed.
    Object copy(const Object& o);
    /// Those copied so far.
    const std::unordered_map<int, int>& numbers() const { return numbers_; }

private:
    Object mapped(const Object& o, int depth);

    Document& from_;
    Document& to_;
    std::unordered_map<int, int> numbers_;
    std::vector<std::pair<Ref, int>> open_;
};

} // namespace bro::pdf::edit
