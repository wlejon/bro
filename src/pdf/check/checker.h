#pragma once

// The checking itself: one of these for each file. The structure is read before
// the contents, which have to be in it, and the fonts after them, when it is
// known which of their characters are shown.

#include "pdf/check/check.h"
#include "pdf/check/xmp.h"
#include "pdf/read/font.h"

#include <map>
#include <memory>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace bro::pdf::check {

using read::Dict;
using read::Object;

class Checker {
public:
    Checker(read::Document& doc, uint8_t standards) : doc_(doc) { report_.asked = standards; }
    Report run();

private:
    // ---- What is found ----
    bool asks(R rule) const { return (rules()[static_cast<size_t>(rule)].standards & report_.asked) != 0; }
    void fail(R rule, const std::string& detail = {}, int object = 0, int page = -1);
    Object at(const Object& o, std::string_view key) { return doc_.at(o, key); }

    // ---- The file and its catalog (check.cpp) ----
    void metadata();
    void file();
    void objects();
    void object(const Object& o, int num, std::string_view via);
    void stream(const Object& o, int num);
    void action(const Object& a, int num);
    void catalog();
    void outputIntents();
    void layers();
    /// Whether an ICC profile is one PDF/A-2 takes, for so many components.
    bool goodProfile(const Object& stream, int components, bool output, std::string& why);

    // ---- Annotations and fields (annotations.cpp) ----
    void annotations(int page);
    void fields();

    // ---- Structure (structure.cpp) ----
    struct Element {
        std::string type;             // the standard one
        Object dict;
        int num = 0, parent = -1;
        std::vector<int> kids;
        bool content = false;         // marked content or an object is in it itself
    };
    void structure();
    void element(const Object& raw, int parent, int depth);
    std::string standardType(const std::string& type, int num);
    void nesting();
    void headings();
    void alternatives();
    void language();
    /// An attribute of an element, from its own or its classes'.
    Object attribute(const Element& e, std::string_view key);
    /// Whether an element or one it is in is of a type.
    bool isIn(int element, std::string_view type) const;

    // ---- Contents (content.cpp) ----
    enum class Cover : uint8_t { None, Decoration, Real };
    struct FontUse {
        Object dict;
        int num = 0, page = -1;
        std::shared_ptr<read::Font> font;
        std::map<uint32_t, int> codes;   // those in its strings, and their lengths
        bool drawn = false;              // some of it not invisible
    };
    struct Frame {   // the contents being read
        Object resources;
        bool own = true;              // the resources are its own
        int page = -1;
        int stream = 0;               // the object marked content is counted in
        Cover cover = Cover::None;    // where it is drawn
        int depth = 0;
    };
    struct Paint {
        Object fill, line;            // colour spaces; null: DeviceGray
        std::shared_ptr<FontUse> font;
        int mode = 0;
    };
    class Reading;
    void contents(int page);
    void form(const Object& raw, const Frame& from, const Paint& paint, Cover cover);
    /// A named resource as it is written, noting where it was looked for in vain.
    Object resource(const Frame& f, std::string_view kind, const std::string& name);
    void colour(const Object& space, const Frame& f, int depth = 0);
    void device(char kind, const Frame& f);
    void image(const Object& o, int num, const Frame& f, bool within);
    void jpeg2000(const Object& o, int num, int page);
    void graphicsState(const Object& gs, const Frame& f, Paint& paint);
    void shading(const Object& s, const Frame& f);
    void pattern(const Object& raw, const Frame& f, const Paint& paint);
    void intent(const Object& name, int num, int page);
    std::shared_ptr<FontUse> fontOf(const Object& raw, const Frame& f, const std::string& name);

    // ---- Fonts (fonts.cpp) ----
    void fonts();
    void font(FontUse& use);
    void composite(FontUse& use);
    void simple(FontUse& use);
    void type3(FontUse& use);
    void unicode(FontUse& use);
    /// The program embedded in a font, and its file; null for a Type 1 one, and
    /// where there is none.
    std::shared_ptr<read::Program> program(FontUse& use, const Object& descriptor, read::Bytes& file);
    /// Holds one character to its glyph (-1: not known) and that glyph's width.
    void glyph(FontUse& use, const read::Program& p, const read::Bytes& file, uint32_t code, int length, int glyph);

    read::Document& doc_;
    Report report_;
    std::map<R, size_t> found_;            // where in the findings
    Xmp xmp_;
    bool xmpRead_ = false;
    std::string xmpWrong_;

    int intentComponents_ = 0;             // of the output intent's profile; 0 without one
    std::vector<Element> elements_;
    std::set<int> elementsSeen_;
    std::map<int, int> objectsIn_;         // annotations and forms, to the element they are in
    std::set<std::pair<int, int>> marks_;  // the stream and number of marked content in the structure
    std::map<int, int> drawn_;             // forms, and how often
    std::set<std::pair<int, Cover>> readForms_;
    std::set<int> readSpaces_, readImages_;   // ICC profiles and pictures
    std::map<std::string, std::shared_ptr<FontUse>> fontsBy_;
    std::vector<std::shared_ptr<FontUse>> fonts_;
    bool transparent_ = false;             // something on the page read now is
};

} // namespace bro::pdf::check
