#pragma once

// What a form control is at, as apart from what its attributes say (HTML
// 4.10.18.1): an input or textarea's value once something has set it, a
// checkbox or radio's checkedness, an option's selectedness, each with the
// dirty flag that says whether its attribute still decides. Everything that
// shows, submits, validates or matches a control reads it here.

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace bro::dom {

class Document;
class Element;
class Node;

/// An <input>'s type, the state its type attribute puts it in.
enum class InputKind : uint8_t {
    Text, Hidden, Search, Tel, Url, Email, Password, Date, Month, Week, Time, LocalDateTime,
    Number, Range, Color, Checkbox, Radio, File, Submit, Image, Reset, Button,
};
/// Text for an unknown or missing type (and for anything but an <input>).
InputKind inputKindOf(const Element* el);
InputKind inputKindNamed(std::string_view type);

/// How an <input>'s `value` property reads and writes (HTML 4.10.5.4).
enum class ValueMode : uint8_t { Value, Default, DefaultOn, Filename };
ValueMode valueModeOf(InputKind kind);

/// Whether the readonly, required and placeholder attributes say anything
/// about an input of that kind.
bool readOnlyApplies(InputKind kind);
bool requiredApplies(InputKind kind);
bool placeholderApplies(InputKind kind);

/// What a press of a <button> does. A button without a type (or an unknown
/// one) submits, unless it carries a command for another element.
enum class ButtonKind : uint8_t { None, Submit, Reset, Button };
/// Of a <button>, and of an <input> of the button types; None for others.
ButtonKind buttonKindOf(const Element* el);

/// The elements :enabled and :disabled are about.
bool canBeDisabled(const Element* el);
/// :read-write: a field that can be typed in, or an editable element.
bool isReadWrite(const Element* el);
/// :placeholder-shown.
bool showsPlaceholder(const Element* el);

/// The controls selectionStart,setSelectionRange and setRangeText apply to.
bool selectionApplies(const Element* el);

enum class SelectionDirection : uint8_t { None, Forward, Backward };

struct ControlState {
    // An input's value (in the value mode) or a textarea's, once dirty; an
    // output's default value, once its value has been set apart from it.
    std::string value;
    bool valueDirty = false;
    bool typed = false;       // `value` is what the user typed last, not sanitized
    int8_t checked = -1;      // -1: as the `checked` attribute says
    bool checkedDirty = false;
    bool indeterminate = false;
    int8_t selected = -1;     // -1: as the `selected` attribute says
    bool selectedDirty = false;
    bool unsettled = true;    // a select whose options have changed since its selection was worked out
    // The option (its nodeId) a select's <selectedcontent>s were last made
    // from, 0 when none was selected.
    static constexpr uint32_t kNoContentYet = 0xffffffffu;
    uint32_t contentOption = kNoContentYet;
    SelectionDirection direction = SelectionDirection::None;
    bool caretAtEnd = false;  // script set the value before there was a text control to have a cursor
    int clickX = 0, clickY = 0;  // where in its picture an image button was clicked last
};

/// The value sanitization algorithm, which layout has (layout/control_value.h).
using ValueSanitizer = std::string (*)(const Element* el, InputKind kind, std::string value);
void setValueSanitizer(ValueSanitizer fn);
/// The same for what the user typed, which may be written in more ways than a
/// value is (a date).
void setTypedReader(ValueSanitizer fn);

/// Whether the element is an HTML one of that (upper-case) tag.
bool isHtmlTag(const Element* el, std::string_view upper);

// ---- Values -----------------------------------------------------------------

/// What an input's or a textarea's `value` reads.
std::string liveValue(const Element* el);
/// What `value =` does. True when it changed the value.
bool setLiveValue(Element* el, const std::string& value);
/// The text in the field, which may not be a value of its type yet ("-", "1e").
std::string editText(const Element* el);
void setEditText(Element* el, const std::string& text);
/// The value was last changed by the user (which is when its length counts).
bool wasTyped(const Element* el);
/// The user has typed something that is no value of the type.
bool hasBadInput(const Element* el);
/// Back to what the attributes and the content say (form.reset()), for an
/// input, a textarea, a select or an output.
void resetControlState(Element* el);
/// A <textarea>'s default value: its child text.
std::string childText(const Element* el);
/// "\r\n" and "\r" as "\n".
std::string withNewlines(const std::string& text);

/// An <output>'s default value, and its value apart from it.
std::string outputDefault(const Element* el);
void setOutputDefault(Element* el, const std::string& value);
void setOutputValue(Element* el, const std::string& value);

// ---- Checkedness ------------------------------------------------------------

bool isChecked(const Element* el);
/// Sets it as script or a click does. A radio checked unchecks its group.
void setChecked(Element* el, bool on);
bool isIndeterminate(const Element* el);
void setIndeterminate(Element* el, bool on);
bool isRadio(const Element* el);
/// The radios of which one can be checked, `el` among them, in tree order.
std::vector<Element*> radioGroupOf(const Element* el);
/// :indeterminate: a checkbox set so, a radio of a group with none checked, a
/// progress bar without a value.
bool matchesIndeterminate(const Element* el);

// ---- Options ----------------------------------------------------------------

/// A select's list of options: the option elements in it, but for those in
/// another option, an <hr>, a <datalist>, a nested select or a nested optgroup.
std::vector<Element*> optionsOf(const Element* select);
/// The select whose list holds the option, or null.
Element* selectOf(const Element* option);
/// The optgroup an option is in, or null.
Element* optgroupOf(const Element* option);
bool isOptionDisabled(const Element* option);
/// 1 for a drop-down box; a list box's rows otherwise.
int displaySizeOf(const Element* select);
/// The option's text as it is shown and submitted: no scripts, spaces collapsed.
std::string optionText(const Element* option);
std::string optionValue(const Element* option);
/// What is shown for it: its label attribute when that says something, else its text.
std::string optionLabel(const Element* option);

bool isSelected(const Element* option);
void setSelected(Element* option, bool on);
int selectedIndexOf(const Element* select);
/// Selects one option and no other; an index that names none selects none.
void setSelectedIndexOf(Element* select, int index);

// ---- Trees and form owners --------------------------------------------------

/// The topmost ancestor: a document's, a shadow root or a detached tree's.
const Node* treeRootOf(const Node* node);
/// In a document, through any shadow roots.
bool isConnected(const Node* node);
/// The first element of that id in `beside`'s own tree.
Element* elementByIdNear(const Element* beside, const std::string& id);
/// The form a control belongs to: the one its `form` attribute names when it
/// is in a document, else its nearest ancestor form.
Element* formOwner(const Element* el);
/// Whether any element was ever given that name, or has it as an id: false
/// says at once that no form has a control called so.
bool mayNameControl(const Document* doc, const std::string& name);
void noteControlName(const std::string& name);
/// Whether any element was ever given that name.
bool nameEverGiven(const std::string& name);

/// Restyles what a change of the control's state can change.
void noteControlChange(Element* el);

// ---- Called by the DOM ------------------------------------------------------

/// An attribute was written or removed; `old` is null when there was none.
void controlAttributeChanged(Element* el, const std::string& name, const std::string* old);
/// `child` has come into a tree, or is about to leave its parent.
void controlInserted(Node* child);
void controlRemoving(Node* child);
/// `child` is out of its tree: a radio whose `form` attribute named a form is
/// now in the group of the one it is in.
void controlRemoved(Node* child);
/// The clone steps of an input, a textarea and an option.
void cloneControlState(const Element* from, Element* to);

/// Runs controlAttributeChanged when the write it stands around is done.
class ControlAttributeGuard {
public:
    ControlAttributeGuard(Element* el, const std::string& name, const std::string* old);
    ~ControlAttributeGuard() {
        if (el_) controlAttributeChanged(el_, name_, old_ ? &*old_ : nullptr);
    }
    ControlAttributeGuard(const ControlAttributeGuard&) = delete;
    ControlAttributeGuard& operator=(const ControlAttributeGuard&) = delete;

private:
    Element* el_ = nullptr;
    std::string name_;
    std::optional<std::string> old_;
};

}  // namespace bro::dom
