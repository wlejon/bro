#pragma once
#include <cstdint>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace bro::dom {

class Document;
class Element;
class Event;
class Node;
class ShadowRoot;

/// What a script layer keeps with an event for one dispatch: the object its
/// listeners are handed. The dispatch ends it once the last listener has run
/// (target, relatedTarget and current target as they are left), and lets go.
class EventHostObject {
public:
    virtual ~EventHostObject() = default;
    virtual void dispatchEnded(Event& event) = 0;
};

class Event {
public:
    Event(const std::string& type, bool bubbles = true, bool cancelable = true);
    virtual ~Event() = default;

    const std::string& type() const { return type_; }
    Element* target() const { return target_; }
    Element* currentTarget() const { return currentTarget_; }
    bool bubbles() const { return bubbles_; }
    bool cancelable() const { return cancelable_; }
    bool composed() const { return composed_; }
    bool defaultPrevented() const { return defaultPrevented_; }
    double timeStamp() const { return timeStamp_; }
    bool isTrusted() const { return isTrusted_; }
    int eventPhase() const { return eventPhase_; }

    // The window is an event target but not an Element, so it is a flag
    // beside the pointer: when set, target()/currentTarget() read null and
    // the scripted event object answers `window` for them.
    bool targetIsWindow() const { return targetIsWindow_; }
    bool currentTargetIsWindow() const { return currentTargetIsWindow_; }

    // A shadow root is an event target on the path too (a DocumentFragment,
    // not an Element): when one is the (current) target, target() /
    // currentTarget() read null and these name it.
    ShadowRoot* targetRoot() const { return targetRoot_; }
    ShadowRoot* currentTargetRoot() const { return currentTargetRoot_; }

    // So is the document, the step between <html> and the window.
    Document* targetDocument() const { return targetDocument_; }
    Document* currentTargetDocument() const { return currentTargetDocument_; }

    // A text node, comment or fragment as the (current) target; the element
    // and shadow root accessors above read null for it.
    Node* targetNode() const { return targetNode_; }
    Node* currentTargetNode() const { return currentTargetNode_; }

    // Whether the current target was in a shadow tree when the dispatch began.
    bool currentTargetInShadowTree() const { return currentTargetInShadowTree_; }
    void setCurrentTargetInShadowTree(bool v) { currentTargetInShadowTree_ = v; }

    void setTarget(Element* t) { clearTarget(); target_ = t; }
    void setCurrentTarget(Element* t) { clearCurrentTarget(); currentTarget_ = t; }
    void setTargetToWindow() { clearTarget(); targetIsWindow_ = true; }
    void setCurrentTargetToWindow() { clearCurrentTarget(); currentTargetIsWindow_ = true; }
    void setTargetToRoot(ShadowRoot* r) { clearTarget(); targetRoot_ = r; }
    void setCurrentTargetToRoot(ShadowRoot* r) { clearCurrentTarget(); currentTargetRoot_ = r; }
    void setTargetToDocument(Document* d) { clearTarget(); targetDocument_ = d; }
    void setCurrentTargetToDocument(Document* d) { clearCurrentTarget(); currentTargetDocument_ = d; }
    void setTargetToNode(Node* n) { clearTarget(); targetNode_ = n; }
    void setCurrentTargetToNode(Node* n) { clearCurrentTarget(); currentTargetNode_ = n; }

    // The other node of a mouse or focus event (mouseover's previous target,
    // blur's next). As each listener sees it: the dispatch retargets it to
    // the listener's own tree, as it does the target.
    Node* relatedNode() const { return relatedNode_; }
    void setRelatedNode(Node* n) { relatedNode_ = n; }
    Element* relatedTarget() const;
    void setRelatedTarget(Element* e);
    // A command or toggle event's `source` is its related node: retargeted
    // like one, but the event is also dispatched where the source retargets to
    // the target itself (a button in the shadow tree of what it opens), and
    // keeps it when the dispatch clears the targets.
    bool relatedIsSource() const { return relatedIsSource_; }
    void setSource(Node* n) { relatedNode_ = n; relatedIsSource_ = true; }

    void setComposed(bool v) { composed_ = v; }
    void setIsTrusted(bool v) { isTrusted_ = v; if (v) composed_ = true; }
    void setEventPhase(int v) { eventPhase_ = v; }
    void preventDefault();
    void stopPropagation();
    void stopImmediatePropagation();
    bool propagationStopped() const { return propagationStopped_; }
    bool immediatePropagationStopped() const { return immediatePropagationStopped_; }
    // The dispatch's end: the event may be dispatched again.
    void clearPropagationStop() { propagationStopped_ = immediatePropagationStopped_ = false; }
    // While a passive listener runs, preventDefault() does nothing.
    bool inPassiveListener() const { return inPassiveListener_; }
    void setInPassiveListener(bool v) { inPassiveListener_ = v; }

    // The dispatch left target and related target null, since they were inside
    // a shadow tree.
    bool targetsCleared() const { return targetsCleared_; }
    void setTargetsCleared(bool v) { targetsCleared_ = v; }

    EventHostObject* hostObject() const { return hostObject_.get(); }
    void setHostObject(std::shared_ptr<EventHostObject> o) { hostObject_ = std::move(o); }
    std::shared_ptr<EventHostObject> takeHostObject() { return std::move(hostObject_); }

private:
    void clearTarget() {
        target_ = nullptr;
        targetRoot_ = nullptr;
        targetDocument_ = nullptr;
        targetNode_ = nullptr;
        targetIsWindow_ = false;
    }
    void clearCurrentTarget() {
        currentTarget_ = nullptr;
        currentTargetRoot_ = nullptr;
        currentTargetDocument_ = nullptr;
        currentTargetNode_ = nullptr;
        currentTargetIsWindow_ = false;
        currentTargetInShadowTree_ = false;
    }

    std::string type_;
    Element* target_ = nullptr;
    Element* currentTarget_ = nullptr;
    ShadowRoot* targetRoot_ = nullptr;
    ShadowRoot* currentTargetRoot_ = nullptr;
    Document* targetDocument_ = nullptr;
    Document* currentTargetDocument_ = nullptr;
    Node* targetNode_ = nullptr;
    Node* currentTargetNode_ = nullptr;
    Node* relatedNode_ = nullptr;
    std::shared_ptr<EventHostObject> hostObject_;
    bool inPassiveListener_ = false;
    bool targetsCleared_ = false;
    bool relatedIsSource_ = false;
    bool targetIsWindow_ = false;
    bool currentTargetIsWindow_ = false;
    bool currentTargetInShadowTree_ = false;
    bool bubbles_;
    bool cancelable_;
    bool composed_ = false;
    bool defaultPrevented_ = false;
    bool propagationStopped_ = false;
    bool immediatePropagationStopped_ = false;
    bool isTrusted_ = false;
    int eventPhase_ = 0; // 0=NONE, 1=CAPTURING, 2=AT_TARGET, 3=BUBBLING
    double timeStamp_;
};

// The C++ carrier for a CustomEvent's `detail`, and the only payload that
// crosses between a scripted realm and a native (C++ / AOT-compiled) listener.
//
// `detail` is carried as a string across boundaries, so
// native listeners can inspect event data uniformly.
class CustomEvent : public Event {
public:
    CustomEvent(const std::string& type, bool bubbles = true, bool cancelable = true);
    ~CustomEvent() override = default;

    const std::string& detail() const { return detail_; }
    void setDetail(const std::string& v) { detail_ = v; }

private:
    std::string detail_;
};

// What a pointer reported at one moment. Pressure below 0 means "derive from
// the buttons" (0.5 while any is held, else 0), the mouse's convention.
struct PointerPoint {
    double clientX = 0, clientY = 0;
    double pressure = -1.0;
    double tangentialPressure = 0;
    double tiltX = 0, tiltY = 0, twist = 0;  // degrees
};

class MouseEvent : public Event {
public:
    MouseEvent(const std::string& type, bool bubbles = true, bool cancelable = true);
    ~MouseEvent() override = default;

    double clientX() const { return clientX_; }
    double clientY() const { return clientY_; }
    double pageX() const { return pageX_; }
    double pageY() const { return pageY_; }
    double screenX() const { return screenX_; }
    double screenY() const { return screenY_; }
    double offsetX() const { return offsetX_; }
    double offsetY() const { return offsetY_; }
    double movementX() const { return movementX_; }
    double movementY() const { return movementY_; }
    int button() const { return button_; }
    int buttons() const { return buttons_; }
    int detail() const { return detail_; }
    bool ctrlKey() const { return ctrlKey_; }
    bool shiftKey() const { return shiftKey_; }
    bool altKey() const { return altKey_; }
    bool metaKey() const { return metaKey_; }

    void setClientX(double v) { clientX_ = v; }
    void setClientY(double v) { clientY_ = v; }
    void setPageX(double v) { pageX_ = v; }
    void setPageY(double v) { pageY_ = v; }
    void setScreenX(double v) { screenX_ = v; }
    void setScreenY(double v) { screenY_ = v; }
    void setOffsetX(double v) { offsetX_ = v; }
    void setOffsetY(double v) { offsetY_ = v; }
    void setMovementX(double v) { movementX_ = v; }
    void setMovementY(double v) { movementY_ = v; }
    void setButton(int v) { button_ = v; }
    void setButtons(int v) { buttons_ = v; }
    void setDetail(int v) { detail_ = v; }
    void setCtrlKey(bool v) { ctrlKey_ = v; }
    void setShiftKey(bool v) { shiftKey_ = v; }
    void setAltKey(bool v) { altKey_ = v; }
    void setMetaKey(bool v) { metaKey_ = v; }

    // PointerEvent payload — MouseEvent doubles as the C++ carrier for
    // synthesized pointer events ("pointerdown"/"pointermove"/…, see
    // Engine::dispatchPointerAlias and the touch input path). Defaults
    // describe the single mouse-driven pointer, so plain mouse events need
    // no extra setup. pressure < 0 means "derive from buttons" (0.5 while
    // any button is held, else 0), the mouse-pointer convention.
    int pointerId() const { return pointerId_; }
    const std::string& pointerType() const { return pointerType_; }
    bool isPrimaryPointer() const { return isPrimaryPointer_; }
    double pressure() const { return pressure_; }
    double tangentialPressure() const { return tangentialPressure_; }
    double tiltX() const { return tiltX_; }
    double tiltY() const { return tiltY_; }
    double twist() const { return twist_; }
    // Everything of `p` but where it was.
    void setPointerPoint(const PointerPoint& p) {
        pressure_ = p.pressure;
        tangentialPressure_ = p.tangentialPressure;
        tiltX_ = p.tiltX;
        tiltY_ = p.tiltY;
        twist_ = p.twist;
    }
    // The reports this move stands for, oldest first, its own the last; empty
    // when it is the only one.
    const std::vector<PointerPoint>& coalescedPoints() const { return coalesced_; }
    void setCoalescedPoints(std::vector<PointerPoint> points) { coalesced_ = std::move(points); }
    // Where a moving pointer is about to be, soonest first.
    const std::vector<PointerPoint>& predictedPoints() const { return predicted_; }
    void setPredictedPoints(std::vector<PointerPoint> points) { predicted_ = std::move(points); }
    void setPointerId(int v) { pointerId_ = v; }
    void setPointerType(const std::string& v) { pointerType_ = v; }
    void setIsPrimaryPointer(bool v) { isPrimaryPointer_ = v; }
    void setPressure(double v) { pressure_ = v; }

private:
    double clientX_ = 0.0;
    double clientY_ = 0.0;
    double pageX_ = 0.0;
    double pageY_ = 0.0;
    double screenX_ = 0.0;
    double screenY_ = 0.0;
    double offsetX_ = 0.0;
    double offsetY_ = 0.0;
    double movementX_ = 0.0;
    double movementY_ = 0.0;
    int button_ = 0;
    int buttons_ = 0;
    int detail_ = 0;
    bool ctrlKey_ = false;
    bool shiftKey_ = false;
    bool altKey_ = false;
    bool metaKey_ = false;
    int pointerId_ = 1;                  // mouse pointer
    std::string pointerType_ = "mouse";
    bool isPrimaryPointer_ = true;
    double pressure_ = -1.0;             // <0: derive from buttons
    double tangentialPressure_ = 0.0;
    double tiltX_ = 0.0, tiltY_ = 0.0, twist_ = 0.0;
    std::vector<PointerPoint> coalesced_, predicted_;
};

class KeyboardEvent : public Event {
public:
    KeyboardEvent(const std::string& type, bool bubbles = true, bool cancelable = true);
    ~KeyboardEvent() override = default;

    const std::string& key() const { return key_; }
    const std::string& code() const { return code_; }
    bool ctrlKey() const { return ctrlKey_; }
    bool shiftKey() const { return shiftKey_; }
    bool altKey() const { return altKey_; }
    bool metaKey() const { return metaKey_; }
    bool repeat() const { return repeat_; }
    bool isComposing() const { return isComposing_; }
    int location() const { return location_; }

    void setKey(const std::string& v) { key_ = v; }
    void setCode(const std::string& v) { code_ = v; }
    void setCtrlKey(bool v) { ctrlKey_ = v; }
    void setShiftKey(bool v) { shiftKey_ = v; }
    void setAltKey(bool v) { altKey_ = v; }
    void setMetaKey(bool v) { metaKey_ = v; }
    void setRepeat(bool v) { repeat_ = v; }
    void setIsComposing(bool v) { isComposing_ = v; }
    void setLocation(int v) { location_ = v; }

    // The modifiers with no member of their own, for getModifierState().
    enum OtherModifier : int { kAltGraph = 1, kCapsLock = 2, kNumLock = 4, kScrollLock = 8 };
    int otherModifiers() const { return otherModifiers_; }
    void setOtherModifiers(int v) { otherModifiers_ = v; }

private:
    std::string key_;
    std::string code_;
    bool ctrlKey_ = false;
    bool shiftKey_ = false;
    bool altKey_ = false;
    bool metaKey_ = false;
    bool repeat_ = false;
    bool isComposing_ = false;
    int location_ = 0; // 0=STANDARD, 1=LEFT, 2=RIGHT, 3=NUMPAD
    int otherModifiers_ = 0;
};

class FocusEvent : public Event {
public:
    FocusEvent(const std::string& type, bool bubbles = false, bool cancelable = false);
    ~FocusEvent() override = default;
};

class WheelEvent : public MouseEvent {
public:
    WheelEvent(const std::string& type, bool bubbles = true, bool cancelable = true);
    ~WheelEvent() override = default;

    static constexpr int DOM_DELTA_PIXEL = 0;
    static constexpr int DOM_DELTA_LINE = 1;
    static constexpr int DOM_DELTA_PAGE = 2;

    double deltaX() const { return deltaX_; }
    double deltaY() const { return deltaY_; }
    double deltaZ() const { return deltaZ_; }
    int deltaMode() const { return deltaMode_; }

    void setDeltaX(double v) { deltaX_ = v; }
    void setDeltaY(double v) { deltaY_ = v; }
    void setDeltaZ(double v) { deltaZ_ = v; }
    void setDeltaMode(int v) { deltaMode_ = v; }

private:
    double deltaX_ = 0.0;
    double deltaY_ = 0.0;
    double deltaZ_ = 0.0;
    int deltaMode_ = 0; // DOM_DELTA_PIXEL
};

struct ClipboardFormats;

// What an edit is about to change, for InputEvent.getTargetRanges(). Offsets
// as the DOM has them: UTF-16 units in a text, a child index in an element.
// The nodes are good until a listener has run; the event object is made
// before the first one does.
struct TargetRange {
    Node* start = nullptr;
    int startOffset = 0;
    Node* end = nullptr;
    int endOffset = 0;
};

class InputEvent : public Event {
public:
    const std::vector<TargetRange>& targetRanges() const { return targetRanges_; }
    void setTargetRanges(std::vector<TargetRange> v) { targetRanges_ = std::move(v); }

    // What a paste or drop into an editing host brings (`dataTransfer`); null
    // for every other edit.
    const std::shared_ptr<ClipboardFormats>& transfer() const { return transfer_; }
    void setTransfer(std::shared_ptr<ClipboardFormats> v) { transfer_ = std::move(v); }

    InputEvent(const std::string& type, bool bubbles = true, bool cancelable = false);
    ~InputEvent() override = default;

    const std::string& data() const { return data_; }
    const std::string& inputType() const { return inputType_; }
    bool isComposing() const { return isComposing_; }

    void setData(const std::string& v) { data_ = v; }
    void setInputType(const std::string& v) { inputType_ = v; }
    void setIsComposing(bool v) { isComposing_ = v; }

private:
    std::string data_;
    std::string inputType_;
    bool isComposing_ = false;
    std::vector<TargetRange> targetRanges_;
    std::shared_ptr<ClipboardFormats> transfer_;
};

// `textInput`: the text a key typed, between its beforeinput and its input.
class TextEvent : public Event {
public:
    explicit TextEvent(const std::string& data) : Event("textInput", /*bubbles=*/true, /*cancelable=*/true), data_(data) {}
    ~TextEvent() override = default;

    const std::string& data() const { return data_; }

private:
    std::string data_;
};

// IME composition events (compositionstart / compositionupdate /
// compositionend). `data` is the current preedit for updates, the text being
// replaced for compositionstart, and the committed text ("" on cancel) for
// compositionend.
class CompositionEvent : public Event {
public:
    CompositionEvent(const std::string& type, bool bubbles = true, bool cancelable = false);
    ~CompositionEvent() override = default;

    const std::string& data() const { return data_; }
    void setData(const std::string& v) { data_ = v; }

private:
    std::string data_;
};

class TransitionEvent : public Event {
public:
    TransitionEvent(const std::string& type, bool bubbles = true, bool cancelable = false);
    ~TransitionEvent() override = default;

    const std::string& propertyName() const { return propertyName_; }
    double elapsedTime() const { return elapsedTime_; }
    const std::string& pseudoElement() const { return pseudoElement_; }

    void setPropertyName(const std::string& v) { propertyName_ = v; }
    void setElapsedTime(double v) { elapsedTime_ = v; }
    void setPseudoElement(const std::string& v) { pseudoElement_ = v; }

private:
    std::string propertyName_;
    double elapsedTime_ = 0.0;
    std::string pseudoElement_;
};

class AnimationEvent : public Event {
public:
    AnimationEvent(const std::string& type, bool bubbles = true, bool cancelable = false);
    ~AnimationEvent() override = default;

    const std::string& animationName() const { return animationName_; }
    double elapsedTime() const { return elapsedTime_; }
    const std::string& pseudoElement() const { return pseudoElement_; }

    void setAnimationName(const std::string& v) { animationName_ = v; }
    void setElapsedTime(double v) { elapsedTime_ = v; }
    void setPseudoElement(const std::string& v) { pseudoElement_ = v; }

private:
    std::string animationName_;
    double elapsedTime_ = 0.0;
    std::string pseudoElement_;
};

// A single entry on ClipboardEvent.clipboardData. Bytes are populated for
// binary items (image/png, image/bmp, …); text is populated for string items.
struct ClipboardItem {
    std::string mime;
    std::vector<uint8_t> bytes;
    std::string text;
};

// The text formats of an event's clipboardData, shared with the script object
// for it: what a copy or cut listener sets there is what the engine puts on
// the clipboard.
struct ClipboardFormats {
    std::vector<std::pair<std::string, std::string>> byType;  // MIME type, text
    bool written = false;                                     // a listener set or cleared one

    std::string get(const std::string& type) const {
        for (const auto& f : byType)
            if (f.first == type) return f.second;
        return std::string();
    }
    void set(const std::string& type, const std::string& text) {
        for (auto& f : byType) {
            if (f.first != type) continue;
            f.second = text;
            return;
        }
        byType.emplace_back(type, text);
    }
    // Every format, for an empty `type`.
    void clear(const std::string& type) {
        for (size_t i = byType.size(); i-- > 0;)
            if (type.empty() || byType[i].first == type) byType.erase(byType.begin() + static_cast<ptrdiff_t>(i));
    }
};

class ClipboardEvent : public Event {
public:
    ClipboardEvent(const std::string& type, bool bubbles = true, bool cancelable = true);
    ~ClipboardEvent() override = default;

    std::string clipboardText() const { return formats_->get("text/plain"); }
    void setClipboardText(const std::string& v) {
        if (v.empty()) formats_->clear("text/plain");
        else formats_->set("text/plain", v);
    }
    const std::shared_ptr<ClipboardFormats>& formats() const { return formats_; }

    const std::vector<ClipboardItem>& items() const { return items_; }
    void addItem(ClipboardItem item) { items_.push_back(std::move(item)); }

private:
    std::shared_ptr<ClipboardFormats> formats_ = std::make_shared<ClipboardFormats>();
    std::vector<ClipboardItem> items_;
};

// HTML SubmitEvent: fired on <form> when the form is submitted interactively
// (not via the .submit() JS method). Carries the submit button that
// triggered the submission, or null if submission wasn't button-triggered.
// Element* is owned by the DOM; the event only holds a non-owning pointer.
class SubmitEvent : public Event {
public:
    SubmitEvent(const std::string& type, bool bubbles = true, bool cancelable = true);
    ~SubmitEvent() override = default;

    Element* submitter() const { return submitter_; }
    void setSubmitter(Element* e) { submitter_ = e; }

private:
    Element* submitter_ = nullptr;
};

/// beforetoggle and toggle: a popover, or a <details>, opening or closing.
class ToggleEvent : public Event {
public:
    ToggleEvent(const std::string& type, bool cancelable) : Event(type, false, cancelable) {}
    const std::string& oldState() const { return oldState_; }
    const std::string& newState() const { return newState_; }
    void setStates(std::string from, std::string to) { oldState_ = std::move(from); newState_ = std::move(to); }

private:
    std::string oldState_, newState_;
};

/// What a button with `command` asks of the element its `commandfor` names.
class CommandEvent : public Event {
public:
    explicit CommandEvent(const std::string& type) : Event(type, false, true) {}
    const std::string& command() const { return command_; }
    void setCommand(std::string command) { command_ = std::move(command); }

private:
    std::string command_;
};

/// scrollsnapchange and scrollsnapchanging: the elements a scroller snaps to.
class SnapEvent : public Event {
public:
    SnapEvent(const std::string& type, bool bubbles) : Event(type, bubbles, false) {}
    Element* snapTargetBlock() const { return block_; }
    Element* snapTargetInline() const { return inline_; }
    void setSnapTargets(Element* block, Element* inlineOne) { block_ = block; inline_ = inlineOne; }

private:
    Element* block_ = nullptr;
    Element* inline_ = nullptr;
};

class DragEvent : public MouseEvent {
public:
    DragEvent(const std::string& type, bool bubbles = true, bool cancelable = true);
    ~DragEvent() override = default;

    // dataTransfer.files paths (for file drops)
    const std::vector<std::string>& files() const { return files_; }
    void addFile(const std::string& path) { files_.push_back(path); }

    // dataTransfer text data
    const std::string& dataText() const { return dataText_; }
    void setDataText(const std::string& v) { dataText_ = v; }

    // An in-page drag (draggable element, not an OS file drop) carries one
    // DataTransfer for the whole gesture: the source fills it in dragstart and
    // every later event reads the same object back. The binding layer swaps in
    // the session's object instead of building a fresh one per event.
    bool isSessionDrag() const { return sessionDrag_; }
    void setSessionDrag(bool v) { sessionDrag_ = v; }

private:
    std::vector<std::string> files_;
    std::string dataText_;
    bool sessionDrag_ = false;
};

struct TouchPoint {
    int identifier = 0;
    Element* target = nullptr;
    double clientX = 0.0;
    double clientY = 0.0;
    double pageX = 0.0;
    double pageY = 0.0;
    double screenX = 0.0;
    double screenY = 0.0;
    double force = 0.0;
};

class TouchEvent : public Event {
public:
    TouchEvent(const std::string& type, bool bubbles = true, bool cancelable = true);
    ~TouchEvent() override = default;

    const std::vector<TouchPoint>& touches() const { return touches_; }
    const std::vector<TouchPoint>& targetTouches() const { return targetTouches_; }
    const std::vector<TouchPoint>& changedTouches() const { return changedTouches_; }

    void addTouch(TouchPoint tp) { touches_.push_back(std::move(tp)); }
    void addTargetTouch(TouchPoint tp) { targetTouches_.push_back(std::move(tp)); }
    void addChangedTouch(TouchPoint tp) { changedTouches_.push_back(std::move(tp)); }

    bool ctrlKey() const { return ctrlKey_; }
    bool shiftKey() const { return shiftKey_; }
    bool altKey() const { return altKey_; }
    bool metaKey() const { return metaKey_; }

    void setCtrlKey(bool v) { ctrlKey_ = v; }
    void setShiftKey(bool v) { shiftKey_ = v; }
    void setAltKey(bool v) { altKey_ = v; }
    void setMetaKey(bool v) { metaKey_ = v; }

private:
    std::vector<TouchPoint> touches_;
    std::vector<TouchPoint> targetTouches_;
    std::vector<TouchPoint> changedTouches_;
    bool ctrlKey_ = false;
    bool shiftKey_ = false;
    bool altKey_ = false;
    bool metaKey_ = false;
};

class GestureEvent : public Event {
public:
    GestureEvent(const std::string& type, bool bubbles = true, bool cancelable = true);
    ~GestureEvent() override = default;

    double scale() const { return scale_; }
    double rotation() const { return rotation_; }
    double clientX() const { return clientX_; }
    double clientY() const { return clientY_; }

    void setScale(double v) { scale_ = v; }
    void setRotation(double v) { rotation_ = v; }
    void setClientX(double v) { clientX_ = v; }
    void setClientY(double v) { clientY_ = v; }

private:
    double scale_ = 1.0;
    double rotation_ = 0.0;
    double clientX_ = 0.0;
    double clientY_ = 0.0;
};

} // namespace bro::dom
