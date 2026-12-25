#pragma once

#include "dom/document.h"
#include "dom/element.h"
#include "dom/text_node.h"
#include "dom/selection.h"
#include "engine/dom_undo.h"
#include "layout/el_input.h"
#include "layout/el_textarea.h"

#include <string>

namespace bro::engine {

class EditUndoScope {
public:
    EditUndoScope(DomUndoHistories* hist, dom::Document* doc,
                  dom::Element* host, dom::TextNode* tn,
                  DomUndoStack::Kind kind);
    void commit();
    /// The text took the place of the break that held an empty line open.
    void tookFiller() { filler_ = true; }

private:
    DomUndoHistories* hist_;
    dom::Document* doc_;
    dom::Element* host_;
    dom::TextNode* tn_;
    DomUndoStack::Kind kind_;
    std::string beforeData_;
    std::string beforeHTML_;
    DomUndoStack::Sel selBefore_;
    bool filler_ = false;
};

/// The caret (the focus end of the selection) in an editing host.
struct EditCaret {
    dom::Selection* sel = nullptr;
    dom::Node* node = nullptr;
    int offset = 0;
    dom::TextNode* text = nullptr;
    dom::Element* host = nullptr;
    explicit operator bool() const { return sel && node && host; }
};
/// A caret between blocks counts as in the nearest line, and is put there unless only `asked` about.
EditCaret editCaretOf(dom::Document* doc, bool asked = false);

/// The focused <input> or <textarea>, which edit their own value.
struct ActiveTextControl {
    dom::Element* el = nullptr;
    layout::ElInput* input = nullptr;
    layout::ElTextarea* textarea = nullptr;
    bool editable = false;
    explicit operator bool() const { return input || textarea; }
};
ActiveTextControl activeTextControlOf(dom::Document* doc);

/// Whether the host takes paragraphs and formats: not where it is `plaintext-only`, or runs along in a line.
bool isRichHost(dom::Element* host);

/// White space at the ends of the text, and runs of it, written so that it shows. The caret is in `tn`.
void rebalanceAfterEdit(dom::Document* doc, dom::TextNode* tn, int caret);
void selectionInsertText(dom::Document* doc, const std::string& text);
dom::TextNode* selectionCaretTextPosition(dom::Document* doc, int& off, bool& created);

} // namespace bro::engine
