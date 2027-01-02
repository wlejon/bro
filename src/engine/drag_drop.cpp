#include "engine/drag_drop.h"

#include "dom/drag_data_store.h"
#include "dom/element.h"
#include "dom/event.h"
#include "dom/event_dispatch.h"
#include "engine/replaced_elements.h"

#include <cmath>
#include <string>
#include <utility>

namespace bro::engine {

namespace {

constexpr float kDragThreshold = 4.0f;

dom::Element* draggableAncestor(dom::Element* el) {
    for (auto* e = el; e; e = e->parentElement()) {
        if (!e->hasAttribute("draggable")) continue;
        std::string v = e->getAttribute("draggable");
        for (char& c : v) c = static_cast<char>(tolower(static_cast<unsigned char>(c)));
        if (v == "true" || v.empty()) return e;
        if (v == "false") return nullptr;
    }
    return nullptr;
}

bool fireDrag(dom::Element* target, const char* type, float x, float y) {
    if (!target) return false;
    dom::DragEvent evt(type, /*bubbles=*/true, /*cancelable=*/true);
    evt.setSessionDrag(true);
    evt.setIsTrusted(true);
    evt.setClientX(x);   evt.setClientY(y);
    evt.setScreenX(x);   evt.setScreenY(y);
    evt.setPageX(x);     evt.setPageY(y);
    applyMouseOffset(evt, target);
    dom::dispatchDomEvent(target, evt);
    return evt.defaultPrevented();
}

bool hasText() {
    const auto& data = dom::dragDataStore().data;
    for (const char* type : {"text/plain", "text/html"})
        if (const auto it = data.find(type); it != data.end() && !it->second.empty()) return true;
    return false;
}

} // namespace

void DragDrop::arm(dom::Element* target, float x, float y) {
    candidate_.reset();
    offer_ = nullptr;
    armed_ = false;
    if (!target) return;
    dom::Element* src = draggableAncestor(target);
    if (!src) return;
    candidate_.assign(src->document(), src);
    startX_ = x;
    startY_ = y;
    armed_ = true;
}

void DragDrop::armSelection(dom::Element* target, float x, float y, std::function<void()> offer) {
    candidate_.assign(target->document(), target);
    offer_ = std::move(offer);
    startX_ = x;
    startY_ = y;
    armed_ = true;
}

bool DragDrop::update(dom::Element* under, float x, float y, int buttons) {
    if (held()) return true;
    if (active_ && (buttons & 1) == 0) {
        cancel();
        return false;
    }

    if (!active_) {
        if (!armed_) return false;
        if (std::abs(x - startX_) < kDragThreshold &&
            std::abs(y - startY_) < kDragThreshold)
            return false;
        dom::Element* src = candidate_.get();
        armed_ = false;
        candidate_.reset();
        const std::function<void()> offer = std::exchange(offer_, nullptr);
        if (!src) return false;

        dom::dragDataStore().reset();
        if (offer) offer();
        selection_ = static_cast<bool>(offer);
        const dom::ElementHandle srcH(src->document(), src);
        const dom::ElementHandle underH(under ? under->document() : nullptr, under);
        if (fireDrag(src, "dragstart", x, y)) {
            dom::dragDataStore().reset();
            return false;
        }
        src = srcH.get();
        under = underH.get();
        if (!src) {
            dom::dragDataStore().reset();
            return false;
        }
        source_.assign(src->document(), src);
        target_.reset();
        dropAllowed_ = false;
        active_ = true;
        held_ = heldNow_ = holding_;
        if (held_) return true;
        started_ = true;
    }
    carry(under, x, y);
    return true;
}

void DragDrop::holdOutside() {
    cancel();
    active_ = held_ = true;
}

void DragDrop::carry(dom::Element* under, float x, float y) {
    if (!active_) return;
    const dom::ElementHandle underH(under ? under->document() : nullptr, under);
    if (dom::Element* src = source_.get())
        fireDrag(src, "drag", x, y);
    under = underH.get();

    dom::Element* prev = target_.get();
    if (under != prev) {
        if (prev) fireDrag(prev, "dragleave", x, y);
        under = underH.get();
        if (under) {
            dropAllowed_ = fireDrag(under, "dragenter", x, y);
            under = underH.get();
            if (under) target_.assign(under->document(), under);
            else {
                target_.reset();
                dropAllowed_ = false;
            }
        } else {
            target_.reset();
            dropAllowed_ = false;
        }
    }

    if (dom::Element* t = target_.get()) {
        if (fireDrag(t, "dragover", x, y)) dropAllowed_ = true;
        // Text goes into a field or an editing host unasked.
        else if (hasText() && takesDroppedText(target_.get())) dropAllowed_ = true;
    }
}

void DragDrop::end() {
    dom::dragDataStore().reset();
    source_.reset();
    target_.reset();
    active_ = started_ = dropAllowed_ = held_ = heldNow_ = selection_ = false;
}

bool DragDrop::finish(dom::Element* under, float x, float y, const TakeText& takeText) {
    armed_ = false;
    offer_ = nullptr;
    candidate_.reset();
    if (!active_) return false;

    dom::Element* t = under ? under : target_.get();
    if (dropAllowed_ && t) {
        const dom::ElementHandle keep(t->document(), t);
        if (!fireDrag(t, "drop", x, y) && takeText && hasText() && keep.get()) takeText(keep.get());
    }

    if (dom::Element* src = source_.get()) fireDrag(src, "dragend", x, y);
    end();
    return true;
}

void DragDrop::leaveWindow(float x, float y) {
    if (!active_) return;
    if (dom::Element* prev = target_.get()) fireDrag(prev, "dragleave", x, y);
    target_.reset();
    dropAllowed_ = false;
}

void DragDrop::cancel() {
    armed_ = false;
    offer_ = nullptr;
    candidate_.reset();
    if (!active_) return;
    if (dom::Element* prev = target_.get()) fireDrag(prev, "dragleave", 0, 0);
    dom::dragDataStore().dropEffect = "none";
    if (dom::Element* src = source_.get()) fireDrag(src, "dragend", 0, 0);
    end();
}

} // namespace bro::engine
