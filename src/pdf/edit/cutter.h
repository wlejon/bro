#pragma once

// A content stream written anew without what it draws within some boxes. What is
// clear of them stays as it was written, operator by operator.

#include "pdf/edit/objects.h"
#include "pdf/edit/redact.h"
#include "pdf/read/font.h"

#include <map>
#include <memory>
#include <set>
#include <string>
#include <unordered_set>
#include <vector>

namespace bro::pdf::edit {

/// A contour without what is within the box, in pieces which overlap one another
/// (they are to be filled NonZero, together).
void cutArea(std::vector<std::vector<gfx::Point>>& contours, const gfx::Rect& box);
/// A line without what is within the box.
void cutLine(std::vector<gfx::Polyline>& lines, const gfx::Rect& box);

class Cutter {
public:
    Cutter(Document& doc, const gfx::Rect& page, std::vector<gfx::Rect> boxes) : doc_(doc), page_(page), boxes_(std::move(boxes)) {}

    struct State {
        gfx::Matrix ctm;   // to points from the page's top left
        std::shared_ptr<read::Font> font;
        float size = 1, charSpace = 0, wordSpace = 0, across = 1, leading = 0, rise = 0, width = 1;
    };
    struct Cut {
        std::string code;
        Object resources;
        bool changed = false;
    };
    /// `state` is what the contents begin with.
    Cut contents(const read::Bytes& code, const Object& resources, const State& state);

    Removed removed;
    std::set<int> replaced;   // the pictures and forms that are no longer drawn as they were

private:
    struct Run;               // one content stream being written
    struct Marked {
        size_t from = 0, to = 0;   // of the operator that began it, in Run::out
        size_t cuts = 0;           // how many there had been
        Object tag, properties;    // null: there is nothing in it to take out
    };

    void operate(Run& r, const std::string& op, std::vector<Object>& a);
    void paint(Run& r, const std::string& op);
    void show(Run& r, const std::vector<Object>& items, const std::string& before, const std::string& plain);
    void drawObject(Run& r, const std::string& name, const std::string& plain);
    void picture(Run& r, const Object& o, const std::string& plain);
    int cutPicture(const Object& o, const Object& resources, const gfx::Matrix& ctm);
    /// The number of the form as it is without them, or 0 when nothing of it is in them.
    int cutForm(const Object& form, const Object& resources, State state);
    int cutPattern(const Object& pattern, const gfx::Matrix& parent);
    void graphicsState(Run& r, const std::string& name, const std::string& plain);
    void endMarked(Run& r);
    Object finished(const Run& r) const;

    std::shared_ptr<read::Font> fontOf(const Object& dict);
    bool hits(const gfx::Rect& r) const;
    bool covers(const gfx::Rect& glyph) const;
    void check() { if (doc_.budget.spent()) throw Refused{"it takes too long, or too much memory"}; }

    Document& doc_;
    gfx::Rect page_;
    std::vector<gfx::Rect> boxes_;
    size_t cuts_ = 0;
    int depth_ = 0;
    std::unordered_set<int> open_;   // forms being written, by number
};

} // namespace bro::pdf::edit
