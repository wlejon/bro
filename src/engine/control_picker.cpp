// The pickers of form controls: the calendar of a date or time field, opened by
// a press on its glyph, and showPicker(), which opens any control's.

#include "engine/base_select_input.h"
#include "engine/date_picker_overlay.h"
#include "engine/element_activation.h"
#include "engine/engine.h"
#include "engine/engine_impl.h"
#include "engine/locale_prefs.h"
#include "engine/replaced_elements.h"

#include "dom/document.h"
#include "dom/element.h"
#include "dom/element_internals.h"
#include "dom/event.h"
#include "dom/event_dispatch.h"
#include "layout/date_value.h"
#include "layout/el_input.h"
#include "layout/el_select.h"
#include "layout/form_control.h"

#include <ctime>
#include <memory>
#include <string>

namespace bro::engine {

namespace {

// The viewer's date and time, as a datetime-local's number.
double viewerNow() {
    const std::time_t t = std::time(nullptr);
    std::tm at{};
#if defined(_WIN32)
    localtime_s(&at, &t);
#else
    localtime_r(&t, &at);
#endif
    return layout::dateMs(at.tm_year + 1900, at.tm_mon + 1, at.tm_mday) +
           ((at.tm_hour * 60.0 + at.tm_min) * 60.0 + at.tm_sec) * 1000.0;
}

}  // namespace

bool openDatePicker(const ControlContext& ctx, dom::Element* el) {
    const layout::ValueKind kind = layout::valueKindOf(el);
    layout::ElInput* input = getElInput(el);
    if (!ctx.overlays || !input || !layout::isDateKind(kind)) return false;
    if (dom::isDisabledControl(el) || el->hasAttribute("readonly")) return false;

    const auto at = input->lastDrawPos();
    DatePickerOverlay::Options o;
    o.anchorX = at.x;
    o.anchorY = at.y;
    o.anchorW = at.w;
    o.anchorH = at.h;
    o.viewportW = static_cast<float>(ctx.viewportW);
    o.viewportH = static_cast<float>(ctx.viewportH);
    o.kind = kind;
    o.range = layout::valueRangeOf(el, kind);
    o.value = layout::parseControlValue(kind, layout::formValue(el));
    o.now = viewerNow();
    o.clearable = !el->hasAttribute("required");
    o.locale = viewerLocale()->data;

    const dom::ElementHandle field(el->document(), el);
    bool* dirty = ctx.dirtyFlag;
    o.onChange = [field, dirty](const std::string& value) {
        dom::Element* e = field.get();
        if (!e) return;
        layout::setFormValue(e, value);
        dom::InputEvent evt("input");
        evt.setIsTrusted(true);
        dom::dispatchDomEvent(e, evt);
        if (dirty) *dirty = true;
    };
    o.onCommit = [field, dirty] {
        dom::Element* e = field.get();
        if (!e) return;
        dom::Event evt("change", true, false);
        evt.setIsTrusted(true);
        dom::dispatchDomEvent(e, evt);
        if (dirty) *dirty = true;
    };
    ctx.overlays->open(std::make_unique<DatePickerOverlay>(std::move(o)), ctx.overlayContext, ctx.renderer);
    if (dirty) *dirty = true;
    return true;
}

void Engine::showControlPicker(dom::Element* el) {
    if (!el) return;
    if (runFilePicker(el)) return;
    // The overlays are drawn over the app's own document.
    if (!impl_->document_ || el->document() != impl_->document_.get()) return;
    flushLayoutForRead(el->document());
    if (dom::isBaseListBox(el)) return;
    if (dom::hasBasePicker(el)) {
        showBaseSelectPicker(el);
        impl_->markAppBaseDirty();
        return;
    }
    if (!el->inputControl() && !el->selectControl()) impl_->ensureReplacedElements(el);

    const ControlContext ctx{impl_->document_.get(), impl_->renderer_.get(), impl_->window_.get(),
                             &impl_->uiDirty_, impl_->overlayMgr_.get(), OverlayContext::App,
                             contentWidth(), contentHeight()};
    layout::ElInput* input = getElInput(el);
    if (input && input->inputType(el) != layout::ElInput::InputType::Color) {
        openDatePicker(ctx, el);
    } else if (input || el->selectControl()) {
        // The list and the colours open as a press on the control opens them.
        MouseDispatchState scratch;
        focusNewControl(ctx, scratch, el, 0, 0);
        if (input && el != impl_->document_->activeElement()) input->setFocused(false);
    }
    impl_->markAppBaseDirty();
}

}  // namespace bro::engine
