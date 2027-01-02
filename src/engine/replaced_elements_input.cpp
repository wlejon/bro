// Shared replaced-element control input handling.
// Used by the Engine for both the app document and system panels.

#include "engine/replaced_elements.h"

#include "dom/control_state.h"
#include "dom/document.h"
#include "dom/element.h"
#include "dom/element_geometry.h"
#include "dom/event.h"
#include "dom/event_dispatch.h"
#include "dom/scroll_controls.h"
#include "engine/base_select_input.h"
#include "engine/element_activation.h"
#include "engine/color_picker_overlay.h"
#include "engine/dropdown_overlay.h"
#include "engine/overlay.h"
#include "dom/element_internals.h"
#include "layout/date_value.h"
#include "layout/draw_traversal.h"
#include "layout/el_select.h"
#include "layout/el_input.h"
#include "layout/el_textarea.h"
#include "layout/form_control.h"
#include "layout/value_change.h"
#include "platform/dialogs.h"
#include "platform/keys.h"
#include "platform/window.h"
#include "util/string_utils.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <string>
#include <vector>

namespace bro::engine {

// ---------------------------------------------------------------------------
// Helpers
// ---------------------------------------------------------------------------

static void safeStartTextInput(platform::Window* window) {
    if (window) window->textInput().start();
}
static void safeStopTextInput(platform::Window* window) {
    if (window) window->textInput().stop();
}

ListPalette listPaletteOf(const dom::Element* control) {
    ListPalette pal;
    auto& style = control->computedStyle();
    auto colorOf = [&](const char* prop, bromath::Color& out) {
        auto it = style.find(prop);
        bromath::Color c;
        if (it != style.end() && !it->second.empty() && it->second != "auto" &&
            layout::DrawTraversal::tryParseColor(it->second, c) && c.a > 0.0f) out = c;
    };
    auto light = [](const bromath::Color& c) { return 0.2126f * c.r + 0.7152f * c.g + 0.0722f * c.b > 0.3f; };
    colorOf("color", pal.text);
    // A list covers what is under it: a see-through background is laid over
    // one its text can be read on.
    bromath::Color back{0, 0, 0, 0};
    colorOf("background-color", back);
    const float under = light(pal.text) ? 0.015f : 1.0f;
    pal.background = {under + (back.r - under) * back.a, under + (back.g - under) * back.a,
                      under + (back.b - under) * back.a, 1.0f};
    colorOf("border-top-color", pal.border);
    colorOf("accent-color", pal.highlight);
    pal.highlightText = light(pal.highlight) ? bromath::Color{0, 0, 0, 1} : bromath::Color{1, 1, 1, 1};
    return pal;
}

// True when the element sits inside a contenteditable host (attribute set to
// anything other than "false") — such hosts take text input too, even though
// they are not replaced-element controls.
static bool insideEditableHost(dom::Element* el) {
    for (auto* e = el; e; e = e->parentElement()) {
        if (!e->hasAttribute("contenteditable")) continue;
        return e->getAttribute("contenteditable") != "false";
    }
    return false;
}


// Where a press puts focus.
//
// HTML only moves focus to a *focusable* element: a form control, a link with
// an href, anything carrying tabindex, or an editing host. A press on ordinary
// content — the <span> inside a syntax-highlighted line, a label, a bare <div>
// — takes focus away from whatever had it and leaves it on the body. It does
// not make that span the activeElement.
//
// Focusing the raw hit target instead is not a cosmetic difference. A widget
// that focuses its own element from its mousedown handler — CodeMirror keeps a
// hidden <textarea> focused and reads keystrokes out of it — had that focus
// taken straight back by whatever the pointer happened to land on, so the
// editor accepted no typing at all. Nearest focusable ancestor, or nothing.
static dom::Element* clickFocusTarget(dom::Element* target) {
    if (dom::Element* of = baseSelectFocus(target)) return of;
    for (auto* e = target; e; e = e->parentElement()) {
        const std::string& tag = e->tagName();
        if (tag == "INPUT" || tag == "input") {
            // type=hidden has no box to click, but it can be reached through a
            // label; it is never focusable either way.
            if (util::toLower(e->getAttribute("type")) == "hidden") continue;
            return e;
        }
        if (tag == "TEXTAREA" || tag == "textarea" ||
            tag == "SELECT"   || tag == "select"   ||
            tag == "BUTTON"   || tag == "button"   ||
            tag == "TERMINAL" || tag == "terminal" ||
            tag == "REMOTEVIEW" || tag == "remoteview")
            return e;
        if ((tag == "A" || tag == "a" || tag == "AREA" || tag == "area") &&
            e->hasAttribute("href"))
            return e;
        if ((tag == "VIDEO" || tag == "AUDIO") && e->hasAttribute("controls")) return e;
        if (e->hasAttribute("tabindex")) return e;
        if (e->hasAttribute("contenteditable") &&
            e->getAttribute("contenteditable") != "false")
            return e;
    }
    return nullptr;
}

// ---------------------------------------------------------------------------
// Event dispatch helpers
// ---------------------------------------------------------------------------

void dispatchControlEvent(const ControlContext&, dom::Element* el,
                          dom::Event& event) {
    if (!el) return;
    dom::dispatchDomEvent(el, event);
}

void dispatchInputEvent(const ControlContext& ctx, dom::Element* el,
                        const std::string& data,
                        const std::string& inputType) {
    if (!el) return;
    dom::InputEvent evt("input");
    evt.setData(data);
    evt.setInputType(inputType);
    evt.setIsTrusted(true);
    dispatchControlEvent(ctx, el, evt);
    *ctx.dirtyFlag = true;
}

void dispatchFocusEvents(const ControlContext& ctx,
                         dom::Element* oldTarget, dom::Element* newTarget) {
    if (oldTarget == newTarget) return;
    const dom::ElementHandle oldH(oldTarget ? oldTarget->document() : nullptr, oldTarget);
    const dom::ElementHandle newH(newTarget ? newTarget->document() : nullptr, newTarget);

    if (dom::Element* o = oldH.get()) {
        dom::FocusEvent blurEvt("blur", false, false);
        blurEvt.setRelatedTarget(newH.get());
        blurEvt.setIsTrusted(true);
        dispatchControlEvent(ctx, o, blurEvt);
    }
    if (dom::Element* o = oldH.get()) {
        dom::FocusEvent focusoutEvt("focusout", true, false);
        focusoutEvt.setRelatedTarget(newH.get());
        focusoutEvt.setIsTrusted(true);
        dispatchControlEvent(ctx, o, focusoutEvt);
    }
    if (dom::Element* n = newH.get()) {
        dom::FocusEvent focusEvt("focus", false, false);
        focusEvt.setRelatedTarget(oldH.get());
        focusEvt.setIsTrusted(true);
        dispatchControlEvent(ctx, n, focusEvt);
    }
    if (dom::Element* n = newH.get()) {
        dom::FocusEvent focusinEvt("focusin", true, false);
        focusinEvt.setRelatedTarget(oldH.get());
        focusinEvt.setIsTrusted(true);
        dispatchControlEvent(ctx, n, focusinEvt);
    }
}

// ---------------------------------------------------------------------------
// The `change` event of a text control
// ---------------------------------------------------------------------------

namespace {

// Where an element stands, well enough to find the same one again after the
// tree it was in has been rebuilt.
//
// The child indices from the root, plus what the element is and what it says.
// An application that redraws a panel builds the same rows in the same order,
// so the redrawn control lands at the same path with the same tag and the same
// text — and a control that is *not* the same one is caught by one of those
// three. Deliberately blunt: this is only ever asked about a press that the
// application has just been made to redraw, and the alternative to a blunt
// answer is no answer at all.
struct ElementPlace {
    std::vector<int> path;   // child index at each level, root first
    std::string tag;
    std::string text;
    bool ok = false;
};

ElementPlace placeOf(dom::Element* el) {
    ElementPlace p;
    if (!el) return p;
    p.tag = el->tagName();
    p.text = el->textContent();
    for (auto* node = el; node; node = node->parentElement()) {
        auto* parent = node->parentElement();
        if (!parent) { p.ok = true; break; }   // reached the root
        const auto kids = parent->children();
        int idx = -1;
        for (size_t i = 0; i < kids.size(); i++) {
            if (kids[i] == node) { idx = static_cast<int>(i); break; }
        }
        if (idx < 0) return {};                 // detached already: no place
        p.path.push_back(idx);
    }
    std::reverse(p.path.begin(), p.path.end());
    return p;
}

// Is this element still in the document, rather than in a subtree somebody
// replaced? A freed node stays resolvable until the deferred free is drained
// (see NodeHandle), so being alive is not the same question.
bool isAttached(dom::Document* doc, dom::Element* el) {
    if (!doc || !el) return false;
    auto* root = doc->documentElement();
    for (auto* node = el; node; node = node->parentElement()) {
        if (node == root) return true;
    }
    return false;
}

dom::Element* elementAt(dom::Document* doc, const ElementPlace& p) {
    if (!p.ok || !doc) return nullptr;
    dom::Element* at = doc->documentElement();
    for (int idx : p.path) {
        if (!at) return nullptr;
        const auto kids = at->children();
        if (idx < 0 || idx >= static_cast<int>(kids.size())) return nullptr;
        at = kids[idx];
    }
    if (!at || at->tagName() != p.tag || at->textContent() != p.text) return nullptr;
    return at;
}

} // namespace

void armValueChange(dom::Element* el) {
    if (auto* input = getElInput(el)) input->armChange(el);
    if (auto* ta = getElTextarea(el)) ta->armChange(el);
}

bool takeValueChange(dom::Element* el) {
    if (auto* input = getElInput(el)) return input->takeChange(el);
    if (auto* ta = getElTextarea(el)) return ta->takeChange(el);
    return false;
}

// ---------------------------------------------------------------------------
// Unfocus previous control
// ---------------------------------------------------------------------------

ClickDisposition unfocusPreviousControl(
    const ControlContext& ctx,
    dom::Element* prevActive)
{
    auto* prevInput = getElInput(prevActive);
    if (prevInput) {
        prevInput->setFocused(false);
        *ctx.dirtyFlag = true;
    }

    auto* prevTextarea = getElTextarea(prevActive);
    if (prevTextarea) {
        prevTextarea->setFocused(false);
        *ctx.dirtyFlag = true;
    }

    // Select dropdowns and color pickers are now managed by OverlayManager;
    // click-outside dismissal is handled there, so nothing to do here.

    return ClickDisposition::PassThrough;
}

// ---------------------------------------------------------------------------
// Focus new control
// ---------------------------------------------------------------------------

int pressOrdinal(const MouseDispatchState& state, dom::Element* target,
                 float clientX, float clientY, double nowMs,
                 double dblThresholdMs, float dblDistPx) {
    const bool continuesStreak =
        target && state.lastClickTarget.get() == target &&
        (nowMs - state.lastClickTimeMs) < dblThresholdMs &&
        std::fabs(clientX - state.lastClickX) < dblDistPx &&
        std::fabs(clientY - state.lastClickY) < dblDistPx;
    return continuesStreak ? state.clickCount + 1 : 1;
}

void focusNewControl(
    const ControlContext& ctx,
    MouseDispatchState& state,
    dom::Element* target,
    float x, float y,
    PressIntent intent)
{
    if (intent.primary && pressBaseSelect(target)) {
        safeStopTextInput(ctx.window);
        *ctx.dirtyFlag = true;
        return;
    }
    auto* newInput = getElInput(target);
    auto* newTextarea = getElTextarea(target);
    auto* newSelect = getElSelect(target);
    // A base select whose list has not the base look: the list others have.
    if (dom::Element* select = intent.primary ? selectWithPlainList(target) : nullptr) {
        target = select;
        newSelect = select->selectControl();
    }

    if (newInput) {
        newInput->setFocused(true);
        auto itype = newInput->inputType(target);

        // A checkbox or radio changes with its click, at the release
        // (dispatchActivatingClick): a press only focuses it.
        if (itype == layout::ElInput::InputType::Range) {
            auto dp = newInput->lastDrawPos();
            float thumbR = newInput->shownThumbRadius();
            float trackStart = dp.x + thumbR;
            float trackEnd = dp.x + dp.w - thumbR;
            float pct = (trackEnd > trackStart) ?
                std::clamp((x - trackStart) / (trackEnd - trackStart), 0.0f, 1.0f) : 0.0f;
            float mn = newInput->rangeMin(), mx = newInput->rangeMax();
            float val = mn + pct * (mx - mn);
            float step = newInput->rangeStep();
            if (step > 0) {
                val = mn + std::round((val - mn) / step) * step;
                val = std::clamp(val, mn, mx);
            }
            char buf[64];
            snprintf(buf, sizeof(buf), "%g", static_cast<double>(val));
            dom::setEditText(target, buf);
            newInput->setDragging(true);
            dispatchInputEvent(ctx, target);
            *ctx.dirtyFlag = true;
        } else if (itype == layout::ElInput::InputType::Color) {
            // Open the engine color picker overlay anchored to this swatch.
            // It offers opacity when the element has the `alpha` attribute.
            if (ctx.overlays) {
                auto dp = newInput->lastDrawPos();
                std::string current = dom::liveValue(target);
                bool withAlpha = target->hasAttribute("alpha");

                bool* dirtyFlag = ctx.dirtyFlag;
                dom::Element* elem = target;

                auto onInput = [dirtyFlag, elem](const std::string& hex) {
                    dom::setEditText(elem, hex);
                    dom::InputEvent evt("input");
                    evt.setData(hex);
                    evt.setIsTrusted(true);
                    dom::dispatchDomEvent(elem, evt);
                    if (dirtyFlag) *dirtyFlag = true;
                };
                auto onCommit = [dirtyFlag, elem](const std::string& hex) {
                    dom::setEditText(elem, hex);
                    dom::Event evt("change");
                    evt.setIsTrusted(true);
                    dom::dispatchDomEvent(elem, evt);
                    if (dirtyFlag) *dirtyFlag = true;
                };

                auto picker = std::make_unique<ColorPickerOverlay>(
                    dp.x, dp.y, dp.w, dp.h,
                    static_cast<float>(ctx.viewportW),
                    static_cast<float>(ctx.viewportH),
                    current, withAlpha,
                    std::move(onInput), std::move(onCommit));
                ctx.overlays->open(std::move(picker), ctx.overlayContext,
                                   ctx.renderer);

                // Enable text input so the hex field receives characters.
                safeStartTextInput(ctx.window);
            }
            *ctx.dirtyFlag = true;
        } else if (newInput->isTextType(target)) {
            // Number spin button click
            bool onSpinButton = false;
            if (newInput->inputType(target) == layout::ElInput::InputType::Number) {
                auto dp = newInput->lastDrawPos();
                float bx = dp.x + dp.w - layout::ElInput::kSpinButtonWidth;
                if (x >= bx && x <= dp.x + dp.w) {
                    onSpinButton = true;
                    std::string val = dom::liveValue(target);
                    float v = val.empty() ? 0 : static_cast<float>(atof(val.c_str()));
                    float step = newInput->rangeStep();
                    float midY = dp.y + dp.h / 2;
                    v += (y < midY) ? step : -step;
                    std::string minAttr = target->getAttribute("min");
                    std::string maxAttr = target->getAttribute("max");
                    if (!minAttr.empty()) v = std::max(v, newInput->rangeMin());
                    if (!maxAttr.empty()) v = std::min(v, newInput->rangeMax());
                    char buf[64];
                    snprintf(buf, sizeof(buf), "%g", static_cast<double>(v));
                    dom::setEditText(target, buf);
                    newInput->setCursorPos(static_cast<int>(strlen(buf)));
                    const dom::ElementHandle spinH(ctx.document, target);
                    dispatchInputEvent(ctx, target);
                    target = spinH.get();
                    if (!target) return;
                }
            }
            if (layout::isDateKind(layout::valueKindOf(target))) {
                const auto dp = newInput->lastDrawPos();
                if (x >= dp.x + dp.w - layout::ElInput::kPickerButtonWidth && x <= dp.x + dp.w)
                    onSpinButton = openDatePicker(ctx, target);
            }
            // Seed the selection from the click. A press on the spin buttons
            // isn't a caret press — it just steps the value, and the caret
            // stays at the end of the number it wrote. Nor is one on a date's
            // glyph.
            if (!onSpinButton) {
                if (intent.ordinal >= 3)      newInput->selectAll();
                else if (intent.arriving && !intent.extend && layout::isDateKind(layout::valueKindOf(target)))
                    newInput->selectAllAtPress(x, y);
                else if (intent.ordinal == 2) newInput->selectWordAtPoint(x, y);
                else                          newInput->caretToPoint(x, y, intent.extend);
            }
            safeStartTextInput(ctx.window);
            *ctx.dirtyFlag = true;
        } else {
            // Button types — no text input
            safeStopTextInput(ctx.window);
            *ctx.dirtyFlag = true;
        }
    } else if (newTextarea) {
        newTextarea->setFocused(true);
        if (intent.ordinal >= 3)      newTextarea->selectAll();
        else if (intent.ordinal == 2) newTextarea->selectWordAtPoint(x, y);
        else                          newTextarea->caretToPoint(x, y, intent.extend);
        safeStartTextInput(ctx.window);
        *ctx.dirtyFlag = true;
    } else if (newSelect) {
        // Open the engine dropdown overlay anchored to this select.
        if (ctx.overlays) {
            auto dp = newSelect->lastDrawPos();
            auto opts = newSelect->getOptions();
            const std::vector<dom::Element*> optionEls = dom::optionsOf(target);
            std::vector<DropdownOverlay::Option> ddOpts;
            ddOpts.reserve(opts.size());
            const dom::Element* group = nullptr;
            for (size_t i = 0; i < opts.size(); ++i) {
                DropdownOverlay::Option o{opts[i].text};
                if (i < optionEls.size()) {
                    const dom::Element* in = dom::optgroupOf(optionEls[i]);
                    o.disabled = dom::isOptionDisabled(optionEls[i]);
                    o.grouped = in != nullptr;
                    if (in && in != group) o.group = in->getAttribute("label");
                    group = in;
                }
                ddOpts.push_back(std::move(o));
            }

            // Resolve font family / size from computed style.
            std::string family = "Arial";
            float fontSize = 16.0f;
            float shownScale = 1.0f;
            {
                auto& style = target->computedStyle();
                auto it = style.find("font-family");
                if (it != style.end() && !it->second.empty()) family = it->second;
                auto sit = style.find("font-size");
                if (sit != style.end()) {
                    char* end = nullptr;
                    float v = std::strtof(sit->second.c_str(), &end);
                    if (end != sit->second.c_str() && v > 0) fontSize = v;
                }
                // Shown as large as the select is: an ancestor's scale makes
                // its anchor (dp, the projected box) larger than laid out,
                // and the list's font and paddings follow.
                const float laidH = target->layoutBox().fullHeight();
                if (laidH > 0.0f && dp.h > 0.0f) shownScale = std::clamp(dp.h / laidH, 0.25f, 8.0f);
                fontSize *= shownScale;
            }

            bool* dirtyFlag = ctx.dirtyFlag;
            // The page may take the select away while its list is open, or in
            // its own `input` listener.
            const dom::ElementHandle handle(target->document(), target);

            // A pick of another option: input, then change (HTML's "send
            // select update notifications"); the one already selected fires
            // nothing.
            auto onSelect = [dirtyFlag, handle](int index) {
                dom::Element* elem = handle.get();
                if (!elem || index == dom::selectedIndexOf(elem)) return;
                const std::vector<dom::Element*> options = dom::optionsOf(elem);
                if (index < 0 || index >= static_cast<int>(options.size()) || dom::isOptionDisabled(options[index])) return;
                layout::setSelectedIndex(elem, index);
                dom::InputEvent inputEvt("input");
                inputEvt.setIsTrusted(true);
                dom::dispatchDomEvent(elem, inputEvt);
                if (dom::Element* still = handle.get()) {
                    dom::Event changeEvt("change", true, false);
                    changeEvt.setIsTrusted(true);
                    dom::dispatchDomEvent(still, changeEvt);
                }
                if (dirtyFlag) *dirtyFlag = true;
            };

            auto dd = std::make_unique<DropdownOverlay>(
                dp.x, dp.y, dp.w, dp.h,
                static_cast<float>(ctx.viewportW),
                static_cast<float>(ctx.viewportH),
                std::move(ddOpts),
                newSelect->selectedIndex(),
                std::move(family), fontSize,
                std::move(onSelect));
            dd->setShownScale(shownScale);
            dd->setPalette(listPaletteOf(target));
            ctx.overlays->open(std::move(dd), ctx.overlayContext, ctx.renderer);
        }
        safeStopTextInput(ctx.window);
        *ctx.dirtyFlag = true;
    } else if (insideEditableHost(target)) {
        // A contenteditable host still takes text input (raw TEXT_INPUT
        // commits insert via the DOM Selection) — without this, clicking
        // into one would stop the window's text input and typing would go dead in
        // windowed mode. IME preedit rendering inside contenteditable is
        // not wired (form controls only).
        safeStartTextInput(ctx.window);
    } else if (target && clickFocusTarget(target) &&
               clickFocusTarget(target)->controlKind() == dom::ControlKind::Terminal) {
        // A press anywhere in a <terminal> focuses it, and it takes typing
        // and IME composition (engine/input_terminal.cpp).
        safeStartTextInput(ctx.window);
        *ctx.dirtyFlag = true;
    } else {
        safeStopTextInput(ctx.window);
    }
}

// ---------------------------------------------------------------------------
// Per-document mouse press/release dispatch
// ---------------------------------------------------------------------------

void applyMouseOffset(dom::MouseEvent& evt, dom::Element* target) {
    if (!target) return;
    dom::AbsolutePoint origin = dom::absoluteContentOrigin(target);
    evt.setOffsetX(evt.clientX() - static_cast<double>(origin.x));
    evt.setOffsetY(evt.clientY() - static_cast<double>(origin.y));
}

bool dispatchDocMousePress(
    const ControlContext& ctx,
    MouseDispatchState& state,
    dom::Element* target,
    dom::MouseEvent& evt,
    float focusX, float focusY,
    PressIntent intent) {

    if (!ctx.document) { state.mouseDownTarget.reset(); return false; }
    if (!target) { state.mouseDownTarget.reset(); return false; }

    // The mousedown goes first, and the focus change is its default action
    // (UI Events / HTML's focus fixup order: mousedown, then change and blur
    // on the field left, then focus): a page that cancels the mousedown keeps
    // the focus where it is. A suggestion list under a text field cancels it
    // so a click on a suggestion leaves the field focused; focus used to move
    // (blurring the field, closing its list) before the page saw the press.
    {
        const ElementPlace place = placeOf(target);
        dom::ElementHandle keep(ctx.document, target);
        dom::Element* before = ctx.document->activeElement();
        evt.setDetail(intent.ordinal);
        dom::dispatchDomEvent(target, evt);
        dom::Element* still = keep.get();
        // A listener that moved the focus itself (focus() on a field it opened)
        // has done the press's focus change: it stands, as in browsers.
        const bool focusMoved = ctx.document->activeElement() != before;
        if (evt.defaultPrevented() || focusMoved) {
            if (still) state.mouseDownTarget.assign(ctx.document, still);
            else state.mouseDownTarget.reset();
            if (ctx.dirtyFlag) *ctx.dirtyFlag = true;
            return false;
        }
        // A mousedown listener that redrew the element pressed: the press goes
        // on with the one standing in its place (the same rule as a redraw off
        // `change`, below), or with nothing.
        target = still ? still : elementAt(ctx.document, place);
        if (!target) {
            state.mouseDownTarget.reset();
            if (ctx.dirtyFlag) *ctx.dirtyFlag = true;
            return false;
        }
    }

    auto* prevActive = ctx.document->activeElement();

    // Give the previously-active control a chance to consume (e.g. dropdown
    // option selection). If consumed, still fire mousedown and bail — caller
    // should not treat the press as normal activation.
    auto disp = unfocusPreviousControl(ctx, prevActive);
    if (disp == ClickDisposition::Consumed) {
        state.mouseDownTarget.assign(ctx.document, target);
        if (ctx.dirtyFlag) *ctx.dirtyFlag = true;
        return true;
    }

    // Focus follows the nearest focusable ancestor, not the hit target — but
    // the press itself still belongs to what was actually clicked, so `target`
    // keeps driving dispatch and control behaviour below.
    dom::Element* focusEl = clickFocusTarget(target);
    ctx.document->setActiveElement(focusEl);
    if (focusEl != prevActive) {
        // A text control that was edited reports it now, before blur — the
        // order browsers use, and the one that matters: a listener reading the
        // model on blur must already have been told what was typed. Only when
        // focus genuinely leaves, which is why this is here rather than in
        // unfocusPreviousControl: a press *inside* the focused field to move
        // the caret goes through that too, and is not a departure.
        if (takeValueChange(prevActive)) {
            // A change listener is application code that has just been handed
            // something new, and the usual thing to do with something new is to
            // redraw — which frees the element this very press is on its way to.
            //
            // **The press survives that.** A browser loses it: click fires only
            // where mousedown and mouseup land on one element, so typing in a
            // field and clicking the button beside it does nothing the first
            // time and works the second, which is the wart every DOM
            // application knows and nobody wants. The engine caused the
            // interleaving — it is the one that reports `change` in the middle
            // of a press — so it is the one that puts the press back: the
            // element is found again where it stood, and only if what stands
            // there now is the same tag with the same text. A control that was
            // genuinely replaced by a different one fails that and the press is
            // dropped, which is the browser's answer and the safe one.
            const ElementPlace place = placeOf(target);
            dom::ElementHandle keep(ctx.document, target);
            // And the field itself, which the same redraw takes with it — blur
            // still has to be dispatched on it, and a field that is gone gets
            // no blur rather than one on a node nothing owns.
            dom::ElementHandle keepPrev(ctx.document, prevActive);
            dom::Event changeEvt("change");
            changeEvt.setIsTrusted(true);
            dispatchControlEvent(ctx, prevActive, changeEvt);
            prevActive = keepPrev.get();
            if (prevActive && !isAttached(ctx.document, prevActive)) prevActive = nullptr;
            // The one it landed on if that is still in the tree — nothing was
            // rebuilt, or not this part of it — and the one standing in its
            // place if it is not.
            dom::Element* still = keep.get();
            if (still && !isAttached(ctx.document, still)) still = nullptr;
            target = still ? still : elementAt(ctx.document, place);
            if (!target) {
                state.mouseDownTarget.reset();
                if (ctx.dirtyFlag) *ctx.dirtyFlag = true;
                return false;
            }
            focusEl = clickFocusTarget(target);
            ctx.document->setActiveElement(focusEl);
        }
        const dom::ElementHandle targetH(ctx.document, target);
        const dom::ElementHandle focusH(ctx.document, focusEl);
        dispatchFocusEvents(ctx, prevActive, focusEl);
        // What the departure will be measured against next time.
        focusEl = focusH.get();
        if (focusEl) armValueChange(focusEl);
        target = targetH.get();
        if (!target) {
            state.mouseDownTarget.reset();
            if (ctx.dirtyFlag) *ctx.dirtyFlag = true;
            return false;
        }
        intent.arriving = true;
    }

    intent.primary = evt.button() == 0;
    const dom::ElementHandle pressTargetH(ctx.document, target);
    focusNewControl(ctx, state, target, focusX, focusY, intent);
    target = pressTargetH.get();
    if (target) state.mouseDownTarget.assign(ctx.document, target);
    else state.mouseDownTarget.reset();
    if (ctx.dirtyFlag) *ctx.dirtyFlag = true;
    return false;
}

// A disabled form control is inert: per HTML it has no activation behavior, so it
// dispatches no click/dblclick (and no submit/reset/disclosure default action).
// Walk up from the event target so a click on a child node (an icon/span inside a
// <button>) counts too, and so a disabled <fieldset> disables its descendants.
static bool isInDisabledControl(dom::Element* el) {
    for (auto* e = el; e; e = e->parentElement()) {
        const std::string& tag = e->tagName();
        const bool formControl =
            tag == "BUTTON"   || tag == "button"   ||
            tag == "INPUT"    || tag == "input"    ||
            tag == "SELECT"   || tag == "select"   ||
            tag == "TEXTAREA" || tag == "textarea" ||
            tag == "FIELDSET" || tag == "fieldset";
        if ((formControl || dom::isScrollControl(e)) && e->hasAttribute("disabled")) return true;
        if (dom::isFormAssociatedCustom(e) && dom::isDisabledControl(e)) return true;
    }
    return false;
}

void dispatchDocMouseRelease(
    const ControlContext& ctx,
    MouseDispatchState& state,
    dom::Element* target,
    dom::MouseEvent& upEvt,
    float clientX, float clientY,
    int button, int buttons, int mod,
    float movementX, float movementY,
    float pageX, float pageY,
    double nowMs,
    double dblThresholdMs,
    float dblDistPx,
    const std::function<dom::Element*()>& hitAgain) {

    // The release target, held across the mouseup and click handlers, which
    // may take it out of the tree (a list repainting its rows on select).
    dom::ElementHandle releaseTarget;
    if (target) releaseTarget.assign(ctx.document, target);

    if (target) {
        upEvt.setDetail(pressOrdinal(state, target, clientX, clientY, nowMs, dblThresholdMs, dblDistPx));
        dom::dispatchDomEvent(target, upEvt);
        target = releaseTarget.get();
    }

    // A click is on the nearest element containing both the press and the
    // release — the UI Events rule. Most presses are on one element and the
    // click is on it; a press on a button's icon that releases a pixel later on
    // the button's own padding is a click on the button, where requiring the
    // two to be the same element (what this did before) dropped it, and
    // hands drift by a pixel all the time. Siblings click their parent, which
    // is what the spec says and rarely what anybody listens for.
    //
    // A press target that has left the tree by the release is a click on
    // nothing — a browser's answer too. An application that rebuilds a button
    // between the press and the release has replaced the thing that was
    // pressed, and putting the click on whatever stands there now would press
    // controls nobody pressed; the one interleaving the engine itself causes,
    // a redraw off `change`, is put back at the press (see
    // dispatchDocMousePress). Never on a disabled form control, which has no
    // activation behavior.
    dom::Element* clickTarget = nullptr;
    if (target) {
        dom::Element* down = state.mouseDownTarget.get();
        if (down == target) clickTarget = target;
        else if (down && isAttached(ctx.document, down)) {
            for (auto* a = target; a && !clickTarget; a = a->parentElement())
                for (auto* d = down; d; d = d->parentElement())
                    if (d == a) { clickTarget = a; break; }
        }
    }
    auto populate = [&](dom::MouseEvent& e) {
        e.setClientX(clientX); e.setClientY(clientY);
        e.setScreenX(clientX); e.setScreenY(clientY);
        e.setPageX(pageX);     e.setPageY(pageY);
        e.setMovementX(movementX); e.setMovementY(movementY);
        e.setButton(button); e.setButtons(buttons);
        e.setCtrlKey((mod & platform::kmod::Ctrl) != 0);
        e.setShiftKey((mod & platform::kmod::Shift) != 0);
        e.setAltKey((mod & platform::kmod::Alt) != 0);
        e.setMetaKey((mod & platform::kmod::Gui) != 0);
        e.setIsTrusted(true);
    };

    // Only the primary button clicks (UI Events): a middle or right
    // press-and-release is an auxclick, with no activation behaviour and no
    // part in double-click counting. Counting it let a left click followed by
    // a right click on the same spot read as a double-click, opening what was
    // only meant to get a context menu. It does break a left-click run.
    if (clickTarget && button != 0) {
        if (!isInDisabledControl(clickTarget)) {
            dom::MouseEvent auxEvt("auxclick", true, true);
            populate(auxEvt);
            auxEvt.setDetail(1);
            applyMouseOffset(auxEvt, clickTarget);
            dom::dispatchDomEvent(clickTarget, auxEvt);
        }
        state.clickCount = 0;
        state.lastClickTarget.reset();
    } else if (clickTarget && !isInDisabledControl(clickTarget)) {
        // The click's own target from here on: the double-click bookkeeping,
        // the activation behaviours and the form walk are all about it.
        dom::Element* target = clickTarget;
        // Rolling double-click detection.
        if (state.lastClickTarget.get() == target &&
            (nowMs - state.lastClickTimeMs) < dblThresholdMs &&
            std::fabs(clientX - state.lastClickX) < dblDistPx &&
            std::fabs(clientY - state.lastClickY) < dblDistPx) {
            state.clickCount++;
        } else {
            state.clickCount = 1;
        }
        state.lastClickTimeMs = nowMs;
        state.lastClickX = clientX;
        state.lastClickY = clientY;
        state.lastClickTarget.assign(ctx.document, target);

        // The click and its activation behaviour (element_activation.cpp):
        // a checkbox or radio toggles, a form submits or resets, a link is
        // followed or downloaded, a label forwards to its control, a
        // <summary> opens its <details> — the one path element.click() and
        // the keyboard take too.
        dom::ElementHandle clickHandle(ctx.document, target);
        dom::MouseEvent clickEvt("click");
        populate(clickEvt);
        clickEvt.setDetail(state.clickCount);
        if (target) applyMouseOffset(clickEvt, target);
        dispatchActivatingClick(target, clickEvt);
        if (ctx.dirtyFlag) *ctx.dirtyFlag = true;

        if (state.clickCount == 2) {
            target = clickHandle.get();
            if (target) {
                dom::MouseEvent dblEvt("dblclick", true, true);
                populate(dblEvt);
                dblEvt.setDetail(2);
                applyMouseOffset(dblEvt, target);
                dom::dispatchDomEvent(target, dblEvt);
            }
        }
    }

    // contextmenu follows a right release whether or not it made a click,
    // and is on what is under the pointer when it fires, as on Windows where
    // a browser hit-tests it after mouseup. When the mouseup or click
    // handlers took the release target out of the tree, the element standing
    // there now gets it; otherwise it would bubble through a detached
    // subtree and never reach the list or page listening for it.
    if (button == 2) {
        dom::Element* ctxTarget = releaseTarget.get();
        if (ctxTarget && !isAttached(ctx.document, ctxTarget)) ctxTarget = nullptr;
        if (!ctxTarget && releaseTarget.held() && hitAgain) ctxTarget = hitAgain();
        if (ctxTarget) {
            dom::MouseEvent ctxEvt("contextmenu", true, true);
            populate(ctxEvt);
            applyMouseOffset(ctxEvt, ctxTarget);
            dom::dispatchDomEvent(ctxTarget, ctxEvt);
        }
    }

    state.mouseDownTarget.reset();
    if (ctx.dirtyFlag) *ctx.dirtyFlag = true;
}

} // namespace bro::engine
