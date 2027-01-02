#include "engine/element_activation.h"

#include "engine/base_select_input.h"
#include "engine/host_runtime_bridge.h"
#include "dom/control_state.h"
#include "dom/document.h"
#include "dom/element.h"
#include "dom/element_geometry.h"
#include "dom/element_internals.h"
#include "dom/event.h"
#include "dom/event_dispatch.h"
#include "dom/node_handle.h"
#include "dom/scroll_controls.h"
#include "dom/shadow_root.h"
#include "layout/form_control.h"
#include "layout/form_validation.h"
#include "platform/dialogs.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <filesystem>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

namespace bro::engine {

namespace {

bool tagIs(const dom::Element* el, const char* lower, const char* upper) {
    if (!el) return false;
    const std::string& t = el->tagName();
    return t == lower || t == upper;
}

std::string lowered(const std::string& s) {
    std::string out = s;
    for (char& c : out) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return out;
}

// A disabled control has no activation behaviour, and neither does anything
// inside a disabled <fieldset>.
bool activationDisabled(dom::Element* el) {
    for (auto* p = el; p; p = p->parentElement()) {
        if (!p->hasAttribute("disabled")) continue;
        if (p == el || tagIs(p, "fieldset", "FIELDSET")) return true;
    }
    return false;
}

std::string utf8(const std::filesystem::path& p) {
    const std::u8string u = p.generic_u8string();
    return std::string(u.begin(), u.end());
}

// Every file under the folders picked, in name order, and each one's path from
// the folder that holds its folder ("photos/2026/a.jpg"): webkitRelativePath.
void filesOfFolders(const std::vector<std::string>& folders, std::vector<std::string>& files,
                    std::vector<std::string>& relative) {
    namespace fs = std::filesystem;
    for (const std::string& folder : folders) {
        fs::path root(std::u8string(folder.begin(), folder.end()));
        if (!root.has_filename()) root = root.parent_path();  // "photos/"
        std::vector<std::pair<std::string, std::string>> found;
        std::error_code ec;
        fs::recursive_directory_iterator it(root, fs::directory_options::skip_permission_denied, ec), end;
        for (; !ec && it != end; it.increment(ec)) {
            std::error_code kind;
            if (!it->is_regular_file(kind) || kind) continue;
            const std::u8string path = it->path().u8string();
            found.emplace_back(utf8(root.filename() / it->path().lexically_relative(root)),
                               std::string(path.begin(), path.end()));
        }
        std::sort(found.begin(), found.end());
        for (auto& [name, path] : found) {
            relative.push_back(std::move(name));
            files.push_back(std::move(path));
        }
    }
}

// The <details> whose disclosure handle `el` is: the first <summary> child of
// a <details>, else null.
dom::Element* detailsOfSummary(dom::Element* el) {
    if (!tagIs(el, "summary", "SUMMARY")) return nullptr;
    dom::Element* parent = el->parentElement();
    if (!parent || !tagIs(parent, "details", "DETAILS")) return nullptr;
    for (auto* c : parent->children()) {
        if (tagIs(c, "summary", "SUMMARY")) return c == el ? parent : nullptr;
    }
    return nullptr;
}

// (Its `toggle` follows from the attribute: dom/details_group.h.)
void toggleDetails(dom::Element* details) {
    if (details->hasAttribute("open")) details->removeAttribute("open");
    else                               details->setAttribute("open", "");
}

std::string inputTypeOf(const dom::Element* el) {
    return tagIs(el, "input", "INPUT") ? lowered(el->getAttribute("type")) : std::string();
}

// Whether `el` has activation behaviour (HTML 6.2.1 / DOM 2.9): the click
// that reaches it does something once dispatched.
bool hasActivationBehavior(dom::Element* el) {
    if (choosableOption(el) || dom::isScrollControl(el)) return true;
    if (isSelectButton(el)) return false;
    if (tagIs(el, "a", "A") || tagIs(el, "area", "AREA")) return el->hasAttribute("href");
    if (tagIs(el, "button", "BUTTON") || tagIs(el, "label", "LABEL")) return true;
    if (tagIs(el, "input", "INPUT")) {
        const std::string t = inputTypeOf(el);
        return t == "checkbox" || t == "radio" || t == "submit" || t == "reset" || t == "image" ||
               t == "file" || t == "button" || t == "color";
    }
    return detailsOfSummary(el) != nullptr;
}

// The next step out on an event's path: the slot a node is assigned to, a
// shadow root's host (for a composed event), else the parent.
dom::Node* pathParent(dom::Node* n, bool composed) {
    if (auto* root = dynamic_cast<dom::ShadowRoot*>(n)) return composed ? root->host() : nullptr;
    if (dom::Element* parent = n->parentElement(); parent && parent->hasShadow() && parent->shadowRoot()) {
        if (dom::Element* slot = parent->shadowRoot()->assignedSlot(n)) return slot;
    }
    return n->parentNode();
}

// What a checkbox or radio's legacy-pre-activation behaviour changed, for
// its legacy-canceled-activation behaviour to put back.
struct PreActivation {
    bool checkable = false;
    bool wasChecked = false;
    bool wasIndeterminate = false;
    dom::ElementHandle previousRadio;
};

PreActivation legacyPreActivation(dom::Element* el) {
    PreActivation pre;
    const std::string t = inputTypeOf(el);
    if (t != "checkbox" && t != "radio") return pre;
    pre.checkable = true;
    pre.wasChecked = dom::isChecked(el);
    if (t == "checkbox") {
        pre.wasIndeterminate = dom::isIndeterminate(el);
        dom::setIndeterminate(el, false);
        dom::setChecked(el, !pre.wasChecked);
    } else if (!pre.wasChecked) {
        pre.previousRadio.assign(el->document(), layout::checkedRadioInGroup(el));
        dom::setChecked(el, true);
    }
    return pre;
}

void legacyCanceledActivation(dom::Element* el, const PreActivation& pre) {
    if (inputTypeOf(el) == "checkbox") {
        dom::setChecked(el, pre.wasChecked);
        dom::setIndeterminate(el, pre.wasIndeterminate);
    } else if (!pre.wasChecked) {
        dom::setChecked(el, false);
        // Back to the member that held the check; none if it has since gone.
        if (dom::Element* prev = pre.previousRadio.get()) dom::setChecked(prev, true);
    }
}

// A <label>'s activation behaviour: focus its labeled control and click it,
// unless the click came from the control itself or from other interactive
// content inside the label (a button or a link beside a checkbox must not
// tick it). The forwarded click carries the original's coordinates and
// trust. `clicked` is where it was dispatched: the event's own target is
// retargeted, or cleared, by the dispatch.
void labelActivation(dom::Element* label, const dom::MouseEvent& click, dom::Element* clicked) {
    dom::Element* control = layout::findLabeledControl(label);
    if (!control || activationDisabled(control)) return;
    for (auto* el = clicked; el && el != label; el = el->parentElement()) {
        if (el == control || layout::isInteractiveContent(el)) return;
    }
    // Focused through element.focus()'s steps, so the engine knows (Space
    // toggles a checkbox afterwards), as a browser's label does for a real
    // click and for label.click() alike.
    hostRuntimeBridge().hostFocusElement(control);
    dom::MouseEvent forwarded("click");
    forwarded.setClientX(click.clientX()); forwarded.setClientY(click.clientY());
    forwarded.setScreenX(click.screenX()); forwarded.setScreenY(click.screenY());
    forwarded.setPageX(click.pageX());     forwarded.setPageY(click.pageY());
    forwarded.setCtrlKey(click.ctrlKey()); forwarded.setShiftKey(click.shiftKey());
    forwarded.setAltKey(click.altKey());   forwarded.setMetaKey(click.metaKey());
    forwarded.setDetail(click.detail());
    forwarded.setIsTrusted(click.isTrusted());
    dispatchActivatingClick(control, forwarded);
}

// The activation behaviour of `el`, its click, at `clicked`, dispatched and not
// cancelled.
void runActivationBehavior(dom::Element* el, const dom::MouseEvent& click, dom::Element* clicked) {
    if (tagIs(el, "option", "OPTION")) {
        chooseOption(el);
        return;
    }
    if (dom::isScrollControl(el)) {
        dom::activateScrollControl(el);
        return;
    }
    const std::string t = inputTypeOf(el);
    if (t == "button") {
        if (!activationDisabled(el)) hostRuntimeBridge().runButtonCommand(el);
        return;
    }
    if (t == "checkbox" || t == "radio") {
        if (!dom::isConnected(el)) return;
        const dom::ElementHandle keep(el->document(), el);
        dom::InputEvent inputEvt("input");
        inputEvt.setIsTrusted(true);
        dom::dispatchDomEvent(el, inputEvt);
        el = keep.get();
        if (!el) return;
        dom::Event changeEvt("change", true, false);
        changeEvt.setIsTrusted(true);
        dom::dispatchDomEvent(el, changeEvt);
        return;
    }
    if (activationDisabled(el)) return;
    if (tagIs(el, "button", "BUTTON") || t == "submit" || t == "reset" || t == "image") {
        const dom::ButtonKind kind = dom::buttonKindOf(el);
        dom::Element* owner = dom::formOwner(el);
        if (t == "image") {
            // The coordinate it submits: (0, 0) unless a pointer chose one.
            const dom::AbsolutePoint at = dom::absoluteContentOrigin(el);
            const bool chosen = click.isTrusted() && click.detail() > 0;
            const auto within = [chosen](double client, float origin) {
                return chosen ? static_cast<int>(std::clamp(std::floor(client - origin), 0.0, 1.0e6)) : 0;
            };
            dom::ControlState& state = el->ensureControlState();
            state.clickX = within(click.clientX(), at.x);
            state.clickY = within(click.clientY(), at.y);
        }
        if (owner && kind == dom::ButtonKind::Submit) requestFormSubmit(owner, el);
        else if (owner && kind == dom::ButtonKind::Reset) resetForm(owner);
        // One with a command in a form does it only when its type says so:
        // it might as well have been meant to submit.
        else if (!owner || lowered(el->getAttribute("type")) == "button")
            hostRuntimeBridge().runButtonCommand(el);
        return;
    }
    if (runFilePicker(el)) return;
    if (tagIs(el, "a", "A") || tagIs(el, "area", "AREA")) {
        // <a download>: save the link's bytes. Building a Blob, minting an
        // object URL and calling link.click() is how every "Export" button on
        // the web works.
        if (hostRuntimeBridge().runAnchorDownload(el)) return;
        hostRuntimeBridge().hostFollowHyperlink(el);
        return;
    }
    if (tagIs(el, "label", "LABEL")) {
        labelActivation(el, click, clicked);
        return;
    }
    if (dom::Element* details = detailsOfSummary(el)) toggleDetails(details);
}

}  // namespace

static std::function<bool(dom::Element*)> s_filePickerHook;

void setFilePickerHook(std::function<bool(dom::Element* el)> hook) { s_filePickerHook = std::move(hook); }

bool runFilePicker(dom::Element* el) {
    if (!tagIs(el, "input", "INPUT")) return false;
    if (lowered(el->getAttribute("type")) != "file") return false;
    if (activationDisabled(el)) return false;
    if (s_filePickerHook && s_filePickerHook(el)) return true;

    dom::ElementHandle field(el->document(), el);
    const bool multiple = el->hasAttribute("multiple");
    std::vector<std::string> picked, relative;
    if (el->hasAttribute("webkitdirectory")) {
        std::vector<std::string> folders;
        std::string refusal;
        if (!platform::Dialogs::showOpenFolderDialog("", multiple, folders, refusal) || folders.empty()) return true;
        filesOfFolders(folders, picked, relative);
    } else {
        picked = platform::Dialogs::pickFiles(el->getAttribute("accept"), multiple);
        if (picked.empty()) return true;  // cancelled: no events, per spec
    }
    el = field.get();
    if (!el) return true;

    el->setSelectedFiles(std::move(picked), std::move(relative));
    dom::noteControlChange(el);

    dom::InputEvent inputEvt("input");
    inputEvt.setIsTrusted(true);
    dom::dispatchDomEvent(el, inputEvt);
    el = field.get();
    if (!el) return true;
    dom::Event changeEvt("change", true, false);
    changeEvt.setIsTrusted(true);
    dom::dispatchDomEvent(el, changeEvt);
    return true;
}

void dispatchActivatingClick(dom::Node* target, dom::MouseEvent& click) {
    if (!target) return;
    // The activation target: the target, else, for a click that bubbles, the
    // nearest ancestor on the event's path with activation behaviour (a <span>
    // in a link or a label).
    dom::Element* const clicked = target->nodeType() == dom::NodeType::Element
                                      ? static_cast<dom::Element*>(target) : target->parentElement();
    dom::Element* activation = nullptr;
    for (dom::Node* n = target; n; n = click.bubbles() ? pathParent(n, click.composed()) : nullptr) {
        if (n->nodeType() != dom::NodeType::Element) continue;
        auto* el = static_cast<dom::Element*>(n);
        if (hasActivationBehavior(el)) { activation = el; break; }
    }
    dom::ElementHandle activationHandle(target->document(), activation);
    dom::ElementHandle clickedHandle(target->document(), clicked);
    PreActivation pre;
    if (activation) pre = legacyPreActivation(activation);
    dom::dispatchDomEventAtNode(target, click);
    activation = activationHandle.get();
    if (!activation) return;
    if (click.defaultPrevented()) {
        if (pre.checkable) legacyCanceledActivation(activation, pre);
        return;
    }
    // A radio that was already checked changes nothing: no input, no change.
    if (pre.checkable && inputTypeOf(activation) == "radio" && pre.wasChecked) return;
    runActivationBehavior(activation, click, clickedHandle.get());
}

void clickElement(dom::Element* el) {
    if (!el) return;
    // A disabled control gets no click at all, as in a browser (and as the
    // hit-tested path's isInDisabledControl gate has it). No focus change
    // either: element.click() never moves focus on the web.
    if (activationDisabled(el)) return;
    dom::MouseEvent click("click");
    dispatchActivatingClick(el, click);
}

void keyboardClick(dom::Element* el) {
    if (!el || activationDisabled(el)) return;
    dom::MouseEvent click("click");
    click.setIsTrusted(true);
    dispatchActivatingClick(el, click);
}

KeyActivation keyActivationFor(dom::Element* el, bool enter, bool space) {
    if (!el || (!enter && !space)) return KeyActivation::None;
    const std::string t = inputTypeOf(el);
    const bool buttonLike = tagIs(el, "button", "BUTTON") || t == "submit" || t == "reset" ||
                            t == "image" || t == "button" || t == "color" || t == "file" ||
                            detailsOfSummary(el) != nullptr || dom::isScrollControl(el);
    if (enter) {
        if (buttonLike) return KeyActivation::Now;
        if ((tagIs(el, "a", "A") || tagIs(el, "area", "AREA")) && el->hasAttribute("href"))
            return KeyActivation::Now;
        return KeyActivation::None;
    }
    if (buttonLike || t == "checkbox" || t == "radio") return KeyActivation::OnKeyUp;
    return KeyActivation::None;
}

bool checkable(dom::Element* el) {
    if (!el || !tagIs(el, "input", "INPUT")) return false;
    const std::string t = inputTypeOf(el);
    return t == "checkbox" || t == "radio";
}

bool implicitSubmission(dom::Element* field) {
    if (!field || !tagIs(field, "input", "INPUT")) return false;
    dom::Element* form = dom::formOwner(field);
    if (!form) return false;
    std::vector<dom::Element*> items;
    layout::collectFormElements(form, items);
    // The form's default button: its first submit button in tree order.
    for (dom::Element* c : items) {
        if (dom::buttonKindOf(c) != dom::ButtonKind::Submit) continue;
        if (!activationDisabled(c)) keyboardClick(c);
        return true;
    }
    // No default button: submit when no more than one field blocks implicit
    // submission (HTML 4.10.21.2).
    int blocking = 0;
    for (dom::Element* c : items) {
        if (!tagIs(c, "input", "INPUT")) continue;
        const std::string t = inputTypeOf(c);
        if (t.empty() || t == "text" || t == "search" || t == "url" || t == "tel" || t == "email" ||
            t == "password" || t == "date" || t == "month" || t == "week" || t == "time" ||
            t == "datetime-local" || t == "number")
            ++blocking;
    }
    if (blocking <= 1) requestFormSubmit(form, nullptr);
    return true;
}

bool checkFormValidity(dom::Element* form) {
    std::vector<dom::Element*> items;
    layout::collectFormElements(form, items);
    std::vector<dom::ElementHandle> handles;
    handles.reserve(items.size());
    for (dom::Element* c : items) handles.emplace_back(c->document(), c);
    bool allValid = true;
    for (const dom::ElementHandle& h : handles) {
        dom::Element* c = h.get();
        if (!c || !layout::willValidate(c) || layout::computeValidity(c).valid()) continue;
        allValid = false;
        dom::Event evt("invalid", false, true);
        evt.setIsTrusted(true);
        dom::dispatchDomEvent(c, evt);
    }
    return allValid;
}

namespace {

// The forms whose submission or reset events are being heard: a listener that
// asks for the same again is not answered.
class BusyForm {
public:
    BusyForm(std::vector<uint64_t>& busy, const dom::Element* form) : busy_(busy), id_(form->nodeId()) {
        entered_ = std::find(busy_.begin(), busy_.end(), id_) == busy_.end();
        if (entered_) busy_.push_back(id_);
    }
    ~BusyForm() {
        if (entered_) std::erase(busy_, id_);
    }
    BusyForm(const BusyForm&) = delete;
    BusyForm& operator=(const BusyForm&) = delete;
    bool entered() const { return entered_; }

private:
    std::vector<uint64_t>& busy_;
    uint64_t id_;
    bool entered_ = false;
};

std::vector<uint64_t> s_submitting, s_resetting;

}  // namespace

void requestFormSubmit(dom::Element* form, dom::Element* submitter) {
    if (!form || !dom::isConnected(form)) return;
    // Listeners may free either.
    const dom::ElementHandle formHandle(form->document(), form);
    const dom::ElementHandle submitterHandle(form->document(), submitter);
    {
        const BusyForm busy(s_submitting, form);
        if (!busy.entered()) return;
        std::vector<dom::Element*> tried;
        layout::collectFormElements(form, tried);
        for (dom::Element* c : tried) c->setUserTouched(true);
        const bool noValidate = form->hasAttribute("novalidate") ||
                                (submitter && submitter->hasAttribute("formnovalidate"));
        if (!noValidate && !checkFormValidity(form)) return;
        form = formHandle.get();
        if (!form) return;

        dom::SubmitEvent evt("submit", true, true);
        evt.setIsTrusted(true);
        evt.setSubmitter(submitterHandle.get());
        dom::dispatchDomEvent(form, evt);
        if (evt.defaultPrevented()) return;
    }
    if (dom::Element* left = formHandle.get()) hostRuntimeBridge().submitForm(left, submitterHandle.get());
}

void resetForm(dom::Element* form) {
    if (!form) return;
    const dom::ElementHandle formHandle(form->document(), form);
    const BusyForm busy(s_resetting, form);
    if (!busy.entered()) return;
    dom::Event resetEvt("reset", true, true);
    resetEvt.setIsTrusted(true);
    dom::dispatchDomEvent(form, resetEvt);
    if (resetEvt.defaultPrevented()) return;
    form = formHandle.get();
    if (!form) return;

    std::vector<dom::Element*> items;
    layout::collectFormElements(form, items);
    // Held by handle: an output's reset replaces what is in it, and a custom
    // control's runs script.
    std::vector<dom::ElementHandle> controls, customs;
    for (dom::Element* c : items)
        (dom::isFormAssociatedCustom(c) ? customs : controls).emplace_back(c->document(), c);
    for (const dom::ElementHandle& h : controls)
        if (dom::Element* c = h.get()) {
            c->setUserTouched(false);
            dom::resetControlState(c);
        }
    for (const dom::ElementHandle& h : customs)
        if (dom::Element* c = h.get()) {
            c->setUserTouched(false);
            hostRuntimeBridge().resetCustomControl(c);
        }
}

}  // namespace bro::engine
