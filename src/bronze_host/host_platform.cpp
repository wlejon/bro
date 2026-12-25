// The small, stateless half of the web platform: the microtask hop, the
// screen, the modal dialogs, and the DOM interface names apps test against.
//
// Nothing here owns state or touches the frame seam. It exists as its own file
// because dom_globals.cpp is about the DOM and the loop, and a grab-bag of
// one-function globals appended to it makes both harder to read than either is
// on its own.
//
// THE INTERFACE NAMES deserve a note, because at first sight they look like
// stubs and they are not. No host value is an instance of one of them: these
// are bare names, and the wrapper families they name have not been converted to
// real classes (`Image` is the one that has — host_image.cpp). What real code
// actually does with these names is TEST THEM:
//
//     if (typeof Node !== 'undefined' && el.nodeType === Node.TEXT_NODE)
//     if (typeof HTMLInputElement !== 'undefined') ... else ...
//
// Both need the name to RESOLVE, and the first needs the constant to be right.
// A name that does not resolve is a ReferenceError that takes the whole module
// down at import time — which is the outcome these prevent. Code that reaches
// for `instanceof` instead of `typeof` gets a TypeError today, and would get
// one from a stub constructor too, because `instanceof` against a function
// with no `prototype` throws rather than answering false. The fix is not a
// better stub: it is converting the family behind the name, at which point
// reading `prototype` mints a real one and the answer is simply true.

#include "bronze_host/bronze_host.h"
#include "bronze_host/host_builder.h"
#include "bronze_host/host_global_kinds.h"
#include "bronze_host/host_runtime.h"
#include "bronze_host/host_web_globals.h"

#include "engine/engine.h"
#include "engine/engine_config.h"
#include "platform/dialogs.h"
#include "platform/window.h"
#include "util/log.h"

#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace bro::bronze_host {

namespace {

// ---------------------------------------------------------------------------
// queueMicrotask
// ---------------------------------------------------------------------------

// Built out of a promise, because that is the only microtask source the embed
// API offers: create one, resolve it, and hang the callback off its `then`.
// The ordering is right — a promise reaction IS a microtask, and it runs at
// the same checkpoint queueMicrotask's own queue is drained at — and the cost
// is one throwaway promise per call, which is what a polyfill would pay too.
//
// A throw out of the callback is reported and swallowed rather than becoming
// an unhandled rejection on a promise nobody can see: the web reports it to
// the global error handler, and an invisible rejection is the one outcome that
// tells the developer nothing.
Value makeQueueMicrotask() {
    return ev::makeFunction(
        [](Value, std::span<const Value> a) -> Value {
            Value fn = argAt(a, 0);
            if (!ev::isFunction(fn))
                return ev::throwTypeError("queueMicrotask: expected a function");
            ev::Persistent cb(fn);
            queueHostMicrotask([cb] {
                ev::CallResult r = ev::call(cb.get(), ev::undefined(), {});
                if (r.thrown) reportBronzeError("queueMicrotask", r.value);
            });
            return ev::undefined();
        },
        1);
}

// reportError(e): what an uncaught throw does, for an error the program has in
// hand. React reports what no error boundary took through it.
Value makeReportError() {
    return ev::makeFunction(
        [](Value, std::span<const Value> a) -> Value {
            if (a.empty()) return ev::throwTypeError("reportError: 1 argument required");
            reportBronzeError("reportError", a[0]);
            return ev::undefined();
        },
        1);
}

// ---------------------------------------------------------------------------
// screen
// ---------------------------------------------------------------------------

// The display the window is on, not the window: three.js's editor uses it to
// decide a default render size (editor/js/Menubar.Render.js), and a `screen`
// that reported the window's own size would make "render at screen resolution"
// mean "render at whatever size the window happens to be".
//
// Accessors rather than values: a window dragged to another monitor changes
// which display these describe, and a snapshot taken at install time would
// still be describing the first one.
//
// HEADLESS PINS TO THE WINDOW, because a test that printed the real
// desktop size would pass or fail depending on whose desk it ran on.
void screenDims(bool avail, double& w, double& h) {
    engine::Engine* e = hostEngine();
    if (!e) { w = h = 0; return; }
    platform::Window* win = e->window();
    if (win && e->displayMode() != engine::DisplayMode::Headless) {
        for (const platform::DisplayInfo& d : win->getDisplays()) {
            if (!d.isCurrent) continue;
            w = avail ? d.workWidth : d.width;
            h = avail ? d.workHeight : d.height;
            return;
        }
    }
    w = e->contentWidth();
    h = e->contentHeight();
}

} // namespace

Value makeScreenValue() {
    ObjectBuilder b;
    auto dim = [](bool wantWidth, bool avail) {
        return [wantWidth, avail](Value, std::span<const Value>) {
            double w = 0, h = 0;
            screenDims(avail, w, h);
            return ev::fromDouble(wantWidth ? w : h);
        };
    };
    b.accessor("width", dim(true, false), nullptr);
    b.accessor("height", dim(false, false), nullptr);
    b.accessor("availWidth", dim(true, true), nullptr);
    b.accessor("availHeight", dim(false, true), nullptr);
    // bro renders RGBA8 everywhere, so these are constants rather than a probe.
    b.set("colorDepth", ev::fromDouble(24.0));
    b.set("pixelDepth", ev::fromDouble(24.0));
    return b.get();
}

namespace {

// ---------------------------------------------------------------------------
// Modal dialogs
// ---------------------------------------------------------------------------

// Straight to DialogBindings, which is where headless's auto-answer lives —
// so an app under a driver script walks through its confirmations
// instead of blocking on a window nobody is looking at.
std::string messageArg(std::span<const Value> a, size_t i) {
    Value v = argAt(a, i);
    if (ev::isObject(v) || ev::isUndefined(v)) return std::string();
    return ev::toUtf8(v);
}

Value makeAlert() {
    return ev::makeFunction(
        [](Value, std::span<const Value> a) {
            platform::Dialogs::showAlert(messageArg(a, 0));
            return ev::undefined();
        },
        1);
}

Value makeConfirm() {
    return ev::makeFunction(
        [](Value, std::span<const Value> a) {
            return ev::fromBool(platform::Dialogs::showConfirm(messageArg(a, 0)));
        },
        1);
}

Value makePrompt() {
    return ev::makeFunction(
        [](Value, std::span<const Value> a) {
            auto answer = platform::Dialogs::showPrompt(messageArg(a, 0),
                                                         messageArg(a, 1));
            if (!answer) return ev::null();
            return ev::fromUtf8(*answer);
        },
        2);
}

// The file dialogs (docs/dialogs-api.js). A refused filter is thrown, not
// returned: the return is an empty list either way, and the caller wrote the
// filter the platform is objecting to.
Value stringArray(const std::vector<std::string>& items) {
    ev::CallResult parsed = ev::parseJson("[]");
    ev::Persistent arr{parsed.value};
    for (uint32_t i = 0; i < items.size(); ++i) {
        ev::Persistent s{ev::fromUtf8(items[i])};
        arr.set(ev::setElement(arr.get(), i, s.get()));
    }
    return arr.get();
}

std::string stringArg(std::span<const Value> a, size_t i) {
    Value v = argAt(a, i);
    if (!ev::isString(v)) return std::string();
    return ev::toUtf8(v);
}

bool boolArg(std::span<const Value> a, size_t i) {
    return i < a.size() && ev::toBool(a[i]);
}

Value makeShowOpenFileDialog() {
    return ev::makeFunction(
        [](Value, std::span<const Value> a) {
            std::vector<std::string> picked;
            std::string refusal;
            if (!platform::Dialogs::showOpenFileDialog(stringArg(a, 0), boolArg(a, 1),
                                                       picked, refusal)) {
                return ev::throwTypeError(refusal);
            }
            return stringArray(picked);
        },
        2);
}

Value makeShowOpenFolderDialog() {
    return ev::makeFunction(
        [](Value, std::span<const Value> a) {
            std::vector<std::string> picked;
            std::string refusal;
            if (!platform::Dialogs::showOpenFolderDialog(stringArg(a, 0), boolArg(a, 1),
                                                         picked, refusal)) {
                return ev::throwTypeError(refusal);
            }
            return stringArray(picked);
        },
        2);
}

Value makeShowSaveFileDialog() {
    return ev::makeFunction(
        [](Value, std::span<const Value> a) {
            std::optional<std::string> saved;
            std::string refusal;
            if (!platform::Dialogs::showSaveFileDialog(stringArg(a, 0), stringArg(a, 1),
                                                       saved, refusal)) {
                return ev::throwTypeError(refusal);
            }
            if (!saved) return ev::null();
            return ev::fromUtf8(*saved);
        },
        2);
}

// The async dialogs' promise: settled from the dialog pump (installDialogPump),
// a path / paths, null / [] for a cancel, a TypeError for a refusal.
Value typeErrorValue(const std::string& message) {
    ev::Persistent text(ev::fromUtf8(message));
    auto ctor = ev::globalValue("TypeError");
    if (ctor.found && ev::isFunction(ctor.value)) {
        ev::Persistent c(ctor.value);
        const Value arg = text.get();
        auto r = ev::construct(c.get(), std::span<const Value>(&arg, 1));
        if (!r.thrown) return r.value;
    }
    return text.get();
}

platform::Dialogs::FileDialogDone settle(Value promise, bool single) {
    auto p = std::make_shared<ev::Persistent>(promise);
    return [p, single](bool ok, std::vector<std::string> picked, std::string refusal) {
        if (!ok) {
            ev::Persistent err(typeErrorValue(refusal));
            ev::rejectPromise(p->get(), err.get());
            return;
        }
        if (single) {
            ev::Persistent v(picked.empty() ? ev::null() : ev::fromUtf8(picked[0]));
            ev::resolvePromise(p->get(), v.get());
            return;
        }
        ev::Persistent v(stringArray(picked));
        ev::resolvePromise(p->get(), v.get());
    };
}

Value makeShowOpenFileDialogAsync() {
    return ev::makeFunction(
        [](Value, std::span<const Value> a) {
            ev::Persistent promise(ev::createPromise());
            platform::Dialogs::openFileDialogAsync(stringArg(a, 0), boolArg(a, 1), settle(promise.get(), false));
            return promise.get();
        },
        2);
}

Value makeShowOpenFolderDialogAsync() {
    return ev::makeFunction(
        [](Value, std::span<const Value> a) {
            ev::Persistent promise(ev::createPromise());
            platform::Dialogs::openFolderDialogAsync(stringArg(a, 0), boolArg(a, 1), settle(promise.get(), false));
            return promise.get();
        },
        2);
}

Value makeShowSaveFileDialogAsync() {
    return ev::makeFunction(
        [](Value, std::span<const Value> a) {
            ev::Persistent promise(ev::createPromise());
            platform::Dialogs::saveFileDialogAsync(stringArg(a, 0), stringArg(a, 1), settle(promise.get(), true));
            return promise.get();
        },
        2);
}

}  // namespace

void queueHostMicrotask(std::function<void()> task) {
    const ev::Persistent promise(ev::createPromise());
    ev::resolvePromise(promise.get(), ev::undefined());
    const ev::Persistent then(ev::getProperty(promise.get(), "then"));
    if (!ev::isFunction(then.get())) {
        LOG_ERROR("[bronze] queueHostMicrotask: promise has no then");
        return;
    }
    const ev::Persistent reaction(ev::makeFunction(
        [task = std::move(task)](Value, std::span<const Value>) -> Value {
            task();
            return ev::undefined();
        },
        1));
    const Value arg = reaction.get();
    const ev::CallResult r = ev::call(then.get(), promise.get(), std::span<const Value>(&arg, 1));
    if (r.thrown) reportBronzeError("queueMicrotask", r.value);
}

void installDialogPump(engine::Engine& engine) {
    engine.addFramePump([] {
        platform::Dialogs::pumpAsync();
        if (ev::microtasksPending()) ev::drainMicrotasks();
    });
}

void installPlatformGlobals() {
    struct Entry { const char* name; Value (*make)(); };
    const Entry entries[] = {
        {"queueMicrotask", makeQueueMicrotask},
        {"reportError", makeReportError},
        {"screen", makeScreenValue},
        {"alert", makeAlert},
        {"confirm", makeConfirm},
        {"prompt", makePrompt},
        {"showOpenFileDialog", makeShowOpenFileDialog},
        {"showOpenFolderDialog", makeShowOpenFolderDialog},
        {"showSaveFileDialog", makeShowSaveFileDialog},
        {"showOpenFileDialogAsync", makeShowOpenFileDialogAsync},
        {"showOpenFolderDialogAsync", makeShowOpenFolderDialogAsync},
        {"showSaveFileDialogAsync", makeShowSaveFileDialogAsync},
    };
    // `screen` is [Replaceable]; the rest are operations.
    for (const Entry& e : entries) ev::registerGlobal(e.name, e.make());
    // window.screenX / screenY (and the screenLeft / screenTop aliases): the
    // window's position on the desktop, live like `screen` is; 0 headless,
    // where there is no desktop to be positioned on.
    {
        auto screenPos = [](bool wantX) {
            return [wantX](Value, std::span<const Value>) {
                engine::Engine* e = hostEngine();
                if (e && e->displayMode() != engine::DisplayMode::Headless) {
                    if (platform::Window* w = e->window()) {
                        int x = 0, y = 0;
                        w->getPosition(x, y);
                        return ev::fromDouble(wantX ? x : y);
                    }
                }
                return ev::fromDouble(0.0);
            };
        };
        ev::GlobalValue gt = ev::globalValue("globalThis");
        if (gt.found && ev::isObject(gt.value)) {
            ObjectBuilder t(gt.value);
            defineReplaceableAttribute(t, "screenX", screenPos(true));
            defineReplaceableAttribute(t, "screenY", screenPos(false));
            defineReplaceableAttribute(t, "screenLeft", screenPos(true));
            defineReplaceableAttribute(t, "screenTop", screenPos(false));
        }
    }
    // Gamepad, GamepadButton, GamepadEvent globals
    installGamepadButtonGlobals();
}

}  // namespace bro::bronze_host
