#include "engine/engine.h"
#include "engine/engine_impl.h"
#include "engine/replaced_elements.h"
#include "engine/input_common.h"
#include "engine/input_editable.h"
#include "platform/clipboard.h"
#include "dom/document.h"
#include "dom/element.h"
#include "dom/element_geometry.h"
#include "dom/event.h"
#include "dom/range.h"
#include "dom/selection.h"
#include "dom/text_node.h"
#include "layout/control_text.h"
#include "layout/el_input.h"
#include "layout/el_textarea.h"
#include "layout/el_terminal.h"
#include "layout/key_handle_result.h"
#include "layout/selection_geometry.h"
#include "layout/shaped_text_metrics.h"
#include "util/time.h"
#include "platform/window.h"

#include <cmath>
#include <cstring>

namespace bro::engine {

void Engine::Impl::dispatchInputEvent(dom::Element* el, const std::string& data,
                                const std::string& inputType, bool isComposing) {
    if (!el) return;
    dom::InputEvent evt("input");
    evt.setData(data);
    evt.setInputType(inputType);
    evt.setIsComposing(isComposing);
    evt.setIsTrusted(true);
    dispatchEvent(el, evt);
    uiDirty_ = true;
}

void Engine::Impl::applyKeyResult(dom::Element* el, const layout::KeyHandleResult& r) {
    if (r.dispatchChange) {
        dom::Event changeEvt("change");
        changeEvt.setIsTrusted(true);
        dispatchEvent(el, changeEvt);
    }
    if (r.dispatchInput) {
        dom::ElementHandle handle(document_.get(), el);
        dispatchInputEvent(el, r.inputData, r.inputType);
        // An edit of a field with a list: its suggestions follow the text.
        if (!r.unfocus) {
            if (dom::Element* live = handle.get()) updateDatalist(live, /*explicitOpen=*/false);
            else return;
        }
    }
    if (r.unfocus) {
        if (takeValueChange(el)) {
            dom::Event changeEvt("change");
            changeEvt.setIsTrusted(true);
            dispatchEvent(el, changeEvt);
        }
        dispatchFocusEvents(el, nullptr);
        if (document_) document_->setActiveElement(nullptr);
        safeStopTextInput(window_.get());
    }
    if (r.handled) {
        markAppBaseDirty();
        updateTextInputArea();
    }
}

bool Engine::Impl::compositionActive() {
    auto* el = document_ ? document_->activeElement() : nullptr;
    if (auto* input = getElInput(el); input && input->isComposing()) return true;
    if (auto* ta = getElTextarea(el); ta && ta->isComposing()) return true;
    if (input_.editComp.active) return true;
    return false;
}

dom::TextNode* Engine::Impl::editableCompositionTarget() {
    if (!input_.editComp.active) return nullptr;
    auto* tn = input_.editComp.node.get();
    if (!document_ || !tn || !document_->ownsNode(tn)) {
        input_.editComp = {};
        return nullptr;
    }
    const std::string& data = tn->data();
    if (input_.editComp.start < 0 || input_.editComp.length < 0 ||
        static_cast<size_t>(input_.editComp.start) + static_cast<size_t>(input_.editComp.length) > data.size() ||
        data.compare(static_cast<size_t>(input_.editComp.start),
                     static_cast<size_t>(input_.editComp.length),
                     input_.editComp.preedit) != 0) {
        input_.editComp = {};
        return nullptr;
    }
    return tn;
}

bool Engine::Impl::editableCompositionUpdate(const std::string& text, int cursorCp,
                                       bool& wasComposing,
                                       std::string& replacedSel,
                                       dom::Element*& hostOut) {
    wasComposing = input_.editComp.active;
    replacedSel.clear();
    hostOut = nullptr;
    if (!document_) return false;
    auto* sel = document_->selection();
    if (!sel) return false;

    if (input_.editComp.active) {
        auto* tn = editableCompositionTarget();
        if (!tn) {
            wasComposing = false;
            return false;
        }
        tn->replaceData(static_cast<size_t>(input_.editComp.start),
                        static_cast<size_t>(input_.editComp.length), text);
        input_.editComp.length = static_cast<int>(text.size());
        input_.editComp.preedit = text;
        sel->collapse(tn, input_.editComp.start +
                              layout::utf8ByteForCodepoint(text, cursorCp));
        hostOut = input_.editComp.host.get();
        document_->markDirty();
        return true;
    }

    auto* focusNode = sel->rangeCount() > 0 ? sel->focusNode() : nullptr;
    auto* host = focusNode ? editableHostOf(focusNode) : nullptr;
    if (!host) return false;

    if (!sel->isCollapsed()) replacedSel = sel->toString();

    const std::string hostBefore = host->innerHTML();
    const auto compSelBefore = DomUndoStack::selectionOf(document_.get(), host);

    int off = 0;
    bool created = false;
    auto* tn = selectionCaretTextPosition(document_.get(), off, created);
    if (!tn) return false;

    input_.editComp.hostBefore = hostBefore;
    input_.editComp.selBefore = compSelBefore;
    input_.editComp.replacedSelection = !replacedSel.empty();
    input_.editComp.active = true;
    input_.editComp.node.assign(document_.get(), tn);
    input_.editComp.host.assign(document_.get(), host);
    input_.editComp.createdNode = created;
    input_.editComp.start = off;
    tn->insertData(static_cast<size_t>(off), text);
    input_.editComp.length = static_cast<int>(text.size());
    input_.editComp.preedit = text;
    sel->collapse(tn, off + layout::utf8ByteForCodepoint(text, cursorCp));
    hostOut = host;
    document_->markDirty();
    return true;
}

bool Engine::Impl::editableCompositionCommit(const std::string& text,
                                       dom::Element*& hostOut, bool cancel) {
    hostOut = nullptr;
    if (!input_.editComp.active) return false;
    auto* host = input_.editComp.host.get();
    auto* tn = editableCompositionTarget();
    if (!tn) return false;
    const int start = input_.editComp.start;
    const int length = input_.editComp.length;
    const bool createdNode = input_.editComp.createdNode;
    const std::string hostBefore = input_.editComp.hostBefore;
    const auto selBefore = input_.editComp.selBefore;
    const bool replacedSelection = input_.editComp.replacedSelection;
    input_.editComp = {};

    if (cancel && replacedSelection && host) {
        host->setInnerHTML(hostBefore);
        host->markStructureDirty();
        DomUndoStack::restoreSelection(document_.get(), host, selBefore);
        document_->markDirty();
        hostOut = host;
        return true;
    }

    tn->replaceData(static_cast<size_t>(start), static_cast<size_t>(length), text);
    auto* sel = document_->selection();
    if (tn->length() == 0 && createdNode && tn->parentNode()) {
        auto* parent = tn->parentNode();
        const auto& kids = parent->childNodes();
        int idx = 0;
        for (size_t i = 0; i < kids.size(); ++i) {
            if (kids[i] == tn) { idx = static_cast<int>(i); break; }
        }
        parent->removeChild(tn);
        if (parent->nodeType() == dom::NodeType::Element)
            static_cast<dom::Element*>(parent)->markStructureDirty();
        if (sel) sel->collapse(parent, idx);
    } else if (sel) {
        sel->collapse(tn, start + static_cast<int>(text.size()));
    }

    if (!cancel && host) {
        editUndo_->forHost(document_.get(), host)
            .recordStructural(host, hostBefore, host->innerHTML(), selBefore,
                              DomUndoStack::selectionOf(document_.get(), host),
                              util::currentTimeMs());
    }

    document_->markDirty();
    hostOut = host;
    return true;
}

bool Engine::Impl::editableCompositionCancel(dom::Element*& hostOut) {
    return editableCompositionCommit("", hostOut, /*cancel=*/true);
}

void Engine::Impl::dispatchCompositionEvent(dom::Element* el, const char* type,
                                      const std::string& data) {
    if (!el) return;
    dom::CompositionEvent evt(type, true,
                              std::strcmp(type, "compositionstart") == 0);
    evt.setData(data);
    evt.setIsTrusted(true);
    dispatchEvent(el, evt);
}

void Engine::Impl::updateTextInputArea() {
    if (!window_ || !document_) return;
    auto* activeEl = document_->activeElement();
    float x = 0, y = 0, w = 0, h = 0;
    bool have = false;
    if (auto* input = getElInput(activeEl);
        input && input->isFocused() && input->isTextType(activeEl)) {
        have = input->caretRect(x, y, w, h);
    } else if (auto* ta = getElTextarea(activeEl); ta && ta->isFocused()) {
        have = ta->caretRect(x, y, w, h);
    } else if (auto* term = focusedTerminal()) {
        have = term->caretRect(x, y, w, h);
    } else if (textMetrics_) {
        auto* sel = document_->selection();
        auto* range = (sel && sel->rangeCount() > 0) ? sel->getRangeAt(0)
                                                     : nullptr;
        auto* node = range ? range->startContainer() : nullptr;
        if (node && document_->ownsNode(node) && inEditableHost(node) &&
            node->nodeType() == dom::NodeType::Text) {
            auto* tn = static_cast<dom::TextNode*>(node);
            float cx = 0, cy = 0, chh = 0;
            if (layout::getCaretRect(document_.get(), tn, range->startOffset(),
                                     *textMetrics_, cx, cy, chh)) {
                dom::Element* ctxEl = nullptr;
                for (dom::Node* n = tn; n; n = n->parentNode()) {
                    if (n->nodeType() == dom::NodeType::Element) {
                        ctxEl = static_cast<dom::Element*>(n);
                        break;
                    }
                }
                auto pr = ctxEl ? dom::projectRectThroughAncestors(ctxEl, cx, cy,
                                                                   1.0f, chh)
                                : dom::AbsoluteRect{cx, cy, 1.0f, chh};
                x = pr.x;
                y = pr.y - scrollY_;
                w = pr.width;
                h = pr.height;
                have = true;
            }
        }
    }
    if (!have) return;
    const int rx = static_cast<int>(std::lround(x));
    const int ry = static_cast<int>(std::lround(y + static_cast<float>(engine_.contentTop())));
    const int rw = static_cast<int>(std::lround(std::max(1.0f, w)));
    const int rh = static_cast<int>(std::lround(std::max(1.0f, h)));
    if (window_) window_->textInput().setArea(rx, ry, rw, rh, 0);
}

void Engine::handleTextEditing(const std::string& text, int start,
                               int /*length*/) {
    if (!impl_->document_) return;
    if (impl_->overlayMgr_->hasModal()) return;
    if (impl_->capturedRemoteView()) return;
    if (impl_->terminalTextEditing(text)) return;

    auto* activeEl = impl_->document_->activeElement();
    auto* input = getElInput(activeEl);
    auto* ta = getElTextarea(activeEl);
    const bool inputOk = input && input->isFocused();
    const bool taOk = !inputOk && ta && ta->isFocused();
    if (!inputOk && !taOk) {
        if (text.empty()) {
            if (!impl_->input_.editComp.active) return;
            dom::Element* host = nullptr;
            if (!impl_->editableCompositionCancel(host)) return;
            impl_->dispatchCompositionEvent(host, "compositionupdate", "");
            impl_->dispatchInputEvent(host, "", "insertCompositionText", true);
            impl_->dispatchCompositionEvent(host, "compositionend", "");
        } else {
            bool wasComposing = false;
            std::string replacedSel;
            dom::Element* host = nullptr;
            if (!impl_->editableCompositionUpdate(text, start, wasComposing,
                                           replacedSel, host)) return;
            if (!wasComposing)
                impl_->dispatchCompositionEvent(host, "compositionstart", replacedSel);
            impl_->dispatchCompositionEvent(host, "compositionupdate", text);
            impl_->dispatchInputEvent(host, text, "insertCompositionText", true);
        }
        impl_->markAppBaseDirty();
        impl_->uiDirty_ = true;
        impl_->updateTextInputArea();
        return;
    }
    const bool wasComposing = inputOk ? input->isComposing() : ta->isComposing();

    if (text.empty()) {
        if (!wasComposing) return;
        layout::KeyHandleResult r = inputOk ? input->compositionCancel(activeEl)
                                            : ta->compositionCancel(activeEl);
        if (!r.handled) return;
        impl_->dispatchCompositionEvent(activeEl, "compositionupdate", "");
        impl_->dispatchInputEvent(activeEl, "", "insertCompositionText", true);
        impl_->dispatchCompositionEvent(activeEl, "compositionend", "");
        impl_->markAppBaseDirty();
        impl_->uiDirty_ = true;
        impl_->updateTextInputArea();
        return;
    }

    std::string replacedSel;
    if (!wasComposing)
        replacedSel = inputOk ? input->selectedText() : ta->selectedText();

    layout::KeyHandleResult r =
        inputOk ? input->compositionUpdate(activeEl, text, start)
                : ta->compositionUpdate(activeEl, text, start);
    if (!r.handled) return;

    if (!wasComposing)
        impl_->dispatchCompositionEvent(activeEl, "compositionstart", replacedSel);
    impl_->dispatchCompositionEvent(activeEl, "compositionupdate", text);
    impl_->dispatchInputEvent(activeEl, text, "insertCompositionText", true);
    impl_->markAppBaseDirty();
    impl_->uiDirty_ = true;
    impl_->updateTextInputArea();
}

void Engine::Impl::commitActiveComposition() {
    if (!document_) return;
    auto* activeEl = document_->activeElement();
    layout::KeyHandleResult r;
    std::string data;
    if (auto* input = getElInput(activeEl);
        input && input->isFocused() && input->isComposing()) {
        data = input->compositionText();
        r = input->compositionCommit(activeEl, data);
    } else if (auto* ta = getElTextarea(activeEl);
               ta && ta->isFocused() && ta->isComposing()) {
        data = ta->compositionText();
        r = ta->compositionCommit(activeEl, data);
    } else if (input_.editComp.active) {
        data = input_.editComp.preedit;
        dom::Element* host = nullptr;
        if (!editableCompositionCommit(data, host)) return;
        dispatchCompositionEvent(host, "compositionupdate", data);
        dispatchInputEvent(host, data, "insertCompositionText", true);
        dispatchCompositionEvent(host, "compositionend", data);
        markAppBaseDirty();
        uiDirty_ = true;
        updateTextInputArea();
        return;
    } else {
        return;
    }
    if (!r.handled) return;
    dispatchCompositionEvent(activeEl, "compositionupdate", data);
    dispatchInputEvent(activeEl, data, "insertCompositionText", true);
    dispatchCompositionEvent(activeEl, "compositionend", data);
    markAppBaseDirty();
    uiDirty_ = true;
    updateTextInputArea();
}

void Engine::handleTextInput(const std::string& text) {
    noteUserActivity();
    // The text goes with its key through the viewer's keyboard settings.
    if (impl_->assistTakesKeys()) {
        impl_->input_.keyAssist->text(text);
        return;
    }
    // The text of a keydown the page cancelled: dropped (engine.h).
    if (impl_->input_.dropTextAfterKeyDown) {
        impl_->input_.dropTextAfterKeyDown = false;
        return;
    }
    if (isControlChar(text)) return;
    // Open Preferences takes the typing (its search, a profile's name).
    if (impl_->systemHandleTextInput(text)) return;
    if (!impl_->document_) return;
    if (impl_->capturedRemoteView()) return;  // its keys went to the remote screen

    if (impl_->overlayMgr_->handleTextInput(text)) {
        impl_->uiDirty_ = true;
        return;
    }
    if (impl_->terminalTextInput(text)) return;

    auto* activeEl = impl_->document_->activeElement();
    layout::KeyHandleResult result;

    {
        layout::KeyHandleResult commit;
        if (auto* textarea = getElTextarea(activeEl);
            textarea && textarea->isFocused() && textarea->isComposing()) {
            commit = textarea->compositionCommit(activeEl, text);
        } else if (auto* input = getElInput(activeEl);
                   input && input->isFocused() && input->isComposing()) {
            commit = input->compositionCommit(activeEl, text);
        }
        if (commit.handled) {
            impl_->dispatchCompositionEvent(activeEl, "compositionupdate", text);
            impl_->dispatchInputEvent(activeEl, text, "insertCompositionText", true);
            impl_->dispatchCompositionEvent(activeEl, "compositionend", text);
            impl_->markAppBaseDirty();
            impl_->uiDirty_ = true;
            impl_->updateTextInputArea();
            return;
        }
        if (impl_->input_.editComp.active) {
            dom::Element* host = nullptr;
            if (impl_->editableCompositionCommit(text, host)) {
                impl_->dispatchCompositionEvent(host, "compositionupdate", text);
                impl_->dispatchInputEvent(host, text, "insertCompositionText", true);
                impl_->dispatchCompositionEvent(host, "compositionend", text);
                impl_->markAppBaseDirty();
                impl_->uiDirty_ = true;
                impl_->updateTextInputArea();
                return;
            }
        }
    }

    if (auto* textarea = getElTextarea(activeEl); textarea && textarea->isFocused()) {
        result = textarea->handleTextInput(activeEl, text);
    } else if (auto* input = getElInput(activeEl); input && input->isFocused()) {
        result = input->handleTextInput(activeEl, text);
    }

    if (result.handled) {
        impl_->applyKeyResult(activeEl, result);
        return;
    }

    impl_->editInsertTextAtSelection(text);
}

void Engine::simulatePaste(const std::string& text) {
    if (!impl_->document_) return;
    if (impl_->terminalPaste(text)) return;

    auto* activeEl = impl_->document_->activeElement();
    dom::Element* target = activeEl ? activeEl : impl_->document_->body();

    dom::ClipboardEvent pasteEvt("paste", true, true);
    pasteEvt.setClipboardText(text);
    if (!text.empty()) {
        pasteEvt.addItem({"text/plain", {}, text});
    }
    pasteEvt.setIsTrusted(true);
    impl_->dispatchEvent(target, pasteEvt);

    if (!pasteEvt.defaultPrevented() && !text.empty() && activeEl) {
        layout::KeyHandleResult r;
        if (auto* input = getElInput(activeEl); input && input->isFocused()) {
            r = input->pasteText(activeEl, text);
        } else if (auto* textarea = getElTextarea(activeEl); textarea && textarea->isFocused()) {
            r = textarea->pasteText(activeEl, text);
        }
        if (r.handled) {
            impl_->applyKeyResult(activeEl, r);
            impl_->uiDirty_ = true;
            return;
        }
    }

    if (pasteEvt.defaultPrevented() || text.empty()) return;
    auto* sel = impl_->document_->selection();
    if (!sel || sel->rangeCount() == 0) return;
    auto* fn = sel->focusNode();
    auto* host = fn ? editableHostOf(fn) : nullptr;
    if (!host) return;
    runEditableMutation(impl_->document_.get(), fn,
        "insertFromPaste", text,
        [&] {
            EditUndoScope undo(impl_->editUndo_.get(), impl_->document_.get(), host, nullptr,
                               DomUndoStack::Kind::Discrete);
            selectionInsertText(impl_->document_.get(), text);
            undo.commit();
        });
    impl_->uiDirty_ = true;
}

std::string Engine::simulateCopy() {
    if (!impl_->document_) return "";

    auto* activeEl = impl_->document_->activeElement();
    dom::Element* target = activeEl ? activeEl : impl_->document_->body();

    std::string text;
    bool fromFormField = false;
    if (activeEl) {
        if (auto* input = getElInput(activeEl); input && input->isFocused()) {
            text = input->selectedText();
            fromFormField = true;
        } else if (auto* textarea = getElTextarea(activeEl); textarea && textarea->isFocused()) {
            text = textarea->selectedText();
            fromFormField = true;
        }
    }
    if (!fromFormField) {
        auto* sel = impl_->document_->selection();
        if (sel && sel->rangeCount() > 0 && !sel->isCollapsed()) {
            auto* fn = sel->focusNode();
            if (fn && editableHostOf(fn)) text = sel->toString();
        }
    }

    dom::ClipboardEvent clipEvt("copy", true, true);
    clipEvt.setClipboardText(text);
    clipEvt.setIsTrusted(true);
    impl_->dispatchEvent(target, clipEvt);

    return text;
}

std::string Engine::simulateCut(
        const std::function<bool(const std::string&)>& commit) {
    if (!impl_->document_) return "";

    auto* activeEl = impl_->document_->activeElement();
    dom::Element* target = activeEl ? activeEl : impl_->document_->body();

    std::string text;
    bool fromFormField = false;
    if (activeEl) {
        if (auto* input = getElInput(activeEl); input && input->isFocused()) {
            text = input->selectedText();
            fromFormField = true;
        } else if (auto* textarea = getElTextarea(activeEl); textarea && textarea->isFocused()) {
            text = textarea->selectedText();
            fromFormField = true;
        }
    }
    auto* sel = impl_->document_->selection();
    dom::Element* ceHost = nullptr;
    dom::Node* ceFocus = nullptr;
    if (!fromFormField && sel && sel->rangeCount() > 0 && !sel->isCollapsed()) {
        ceFocus = sel->focusNode();
        ceHost = ceFocus ? editableHostOf(ceFocus) : nullptr;
        if (ceHost) text = sel->toString();
    }

    dom::ClipboardEvent clipEvt("cut", true, true);
    clipEvt.setClipboardText(text);
    clipEvt.setIsTrusted(true);
    impl_->dispatchEvent(target, clipEvt);

    if (commit && !text.empty() && !commit(text)) return std::string();

    if (!clipEvt.defaultPrevented() && !text.empty() && activeEl) {
        bool cut = false;
        if (auto* input = getElInput(activeEl)) {
            cut = input->cutSelection(activeEl);
        } else if (auto* textarea = getElTextarea(activeEl)) {
            cut = textarea->cutSelection(activeEl);
        }
        if (cut) {
            dom::InputEvent inputEvt("input", true, false);
            inputEvt.setInputType("deleteByCut");
            inputEvt.setIsTrusted(true);
            impl_->dispatchEvent(activeEl, inputEvt);
            if (activeEl->document()) activeEl->document()->markDirty();
            impl_->uiDirty_ = true;
        }
    }

    if (!clipEvt.defaultPrevented() && !text.empty() && ceHost) {
        runEditableMutation(impl_->document_.get(), ceFocus,
            "deleteByCut", "",
            [&] {
                EditUndoScope undo(impl_->editUndo_.get(), impl_->document_.get(), ceHost, nullptr,
                                   DomUndoStack::Kind::Discrete);
                auto* range = sel->getRangeAt(0);
                if (!range) return;
                dom::Node* after = nullptr; int afterOff = 0;
                deleteRangeContents(impl_->document_.get(), *range, after, afterOff);
                if (after) sel->collapse(after, afterOff);
                undo.commit();
            });
        impl_->uiDirty_ = true;
    }

    return text;
}

} // namespace bro::engine
