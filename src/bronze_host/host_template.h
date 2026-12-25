#pragma once

#include "bronze_host/host_class.h"

#include <string>

namespace bro::engine { class Engine; }

namespace bro::dom { class Document; class Element; }

namespace bro::bronze_host {

void decorateTemplateProto(ObjectBuilder& b);

// HTMLDialogElement's members (host_dialog.cpp).
void decorateDialogProto(ObjectBuilder& b);
// The engine-side hooks a modal dialog needs: Escape's close request.
void installDialogHooks(engine::Engine& engine);
/// A press on `pressed` (null: on nothing) asks the newest open dialog of `doc`
/// to close when its closedby is any and it is outside it.
void dismissDialog(dom::Document* doc, dom::Element* pressed);
/// Closes `dialog` answered with `button` (null: with nothing), as a form of method=dialog does.
void closeDialogWith(dom::Element* dialog, dom::Element* button);
/// Does what `button` with a `command` of show-modal, close or request-close asks of it.
void runDialogCommand(dom::Element* dialog, dom::Element* button, const std::string& command);

}  // namespace bro::bronze_host
