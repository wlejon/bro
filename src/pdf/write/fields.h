#pragma once

// A document's controls as fields of the PDF that can be filled in (AcroForm):
// text inputs, textareas, selects, checkboxes and radio buttons. The page draws
// a control's box; what is in it is the field's appearance, drawn as the page
// draws it, so that nothing old is under a value typed later. Other controls,
// and those turned or partly out of sight, stay part of the page.

#include "gfx/geometry.h"
#include "pdf/write/painter.h"

#include <cstddef>
#include <string>
#include <unordered_set>
#include <vector>

namespace bro::dom { class Element; }
namespace bro::render { class Renderer; }

namespace bro::pdf::write {

class Fields {
public:
    /// Forgets what was taken since the last settle(): the sheet is drawn anew.
    void begin() { pending_.clear(); }
    /// Whether `el` is a control that can become a field.
    static bool suits(const dom::Element* el) { return kindOf(el) != Kind::None; }
    /// `el` is about to be drawn by `p`, its layout box's coordinates moved by
    /// the offsets. True when it becomes a field, and its content is not to be.
    bool take(dom::Element* el, const Painter& p, float offsetX, float offsetY);
    /// The sheet is drawn, `height` px high: draws the appearances of what was
    /// taken, while the document is laid out as it is on that sheet.
    void settle(Pool& pool, render::Renderer& shaper, size_t sheet, float height);

    /// Writes the fields; with `tags`, each is made part of the structure. The
    /// form's object; 0: there are none.
    int write(Doc& doc, const std::vector<int>& pages, Tags* tags);
    /// Those of a sheet, once written, as an /Annots array's inside.
    std::string annotations(size_t sheet) const;

private:
    enum class Kind : uint8_t { None, Text, Area, Choice, Check, Radio };
    static Kind kindOf(const dom::Element* el);

    struct Widget {
        dom::Element* element = nullptr;
        Kind kind = Kind::None;
        float width = 0, height = 0;        // px of the element's own, which
        float insetX = 0, insetY = 0;       // its content box is this far inside
        gfx::Rect box;                      // on the sheet, px
        float scaleX = 1, scaleY = 1;       // from the one to the other
        size_t sheet = 0;
        float sheetHeight = 0;
        int object = 0, shown = 0, off = 0; // its appearances; `off` a button's
    };
    struct Field {
        std::vector<size_t> widgets;        // one, or a radio group's
    };
    // The fields by their names, whose parts have dots between them.
    struct Name {
        std::string part;
        int parent = -1, object = 0, field = -1;
        std::vector<int> kids;
    };

    static int look(Pool& pool, render::Renderer& shaper, const Widget& w, int state);
    int nameField(std::vector<Name>& names, std::string name, int field) const;
    std::string widgetBody(const Widget& w, const std::vector<int>& pages, Tags* tags) const;
    std::string textBody(const Widget& w, std::string& fonts) const;
    std::string choiceBody(const Widget& w, std::string& fonts) const;

    std::vector<Widget> pending_, widgets_;
    std::unordered_set<const dom::Element*> taken_;
};

} // namespace bro::pdf::write
