// Native message boxes and file dialogs through SDL.
#include "platform/dialogs.h"
#include "platform/sdl/sdl_backend.h"
#include "platform/sdl/sdl_window.h"
#include "util/interrupt.h"
#include "util/log.h"

#include <SDL3/SDL.h>
#include <SDL3/SDL_dialog.h>
#include <SDL3/SDL_messagebox.h>

#include <atomic>
#include <cstdlib>
#include <cstring>
#include <string>

#if defined(__linux__)
#include <unistd.h>
#endif

namespace bro::platform {

#ifdef __APPLE__
void sdlMacCancelDialog(SDL_Window* window);  // sdl_dialogs_mac.mm
#endif

namespace {

#ifdef _WIN32
constexpr int kMaxDialogCallbacks = 2;
#else
constexpr int kMaxDialogCallbacks = 1;
#endif

struct DialogResult {
    std::atomic<bool> haveResult{false};
    std::atomic<int> callbackCount{0};
    std::vector<std::string> files;
    // Why the dialog was refused, read out of SDL on the thread that set it.
    // SDL's error is thread-local and the refusal that matters here — a filter
    // SDL will not accept — is delivered synchronously from
    // `SDL_ShowOpenFileDialog` itself, but a backend may refuse from a thread
    // of its own. Taking it here rather than after the wait is the only
    // spelling that is right in both cases.
    std::string error;
};

void SDLCALL dialogCallback(void* userdata, const char* const* filelist, int /*filter*/) {
    auto* result = static_cast<DialogResult*>(userdata);
    if (filelist) {
        for (const char* const* p = filelist; *p; ++p) {
            result->files.emplace_back(*p);
        }
        result->haveResult.store(true, std::memory_order_release);
    } else if (result->error.empty()) {
        const char* msg = SDL_GetError();
        result->error = msg && *msg ? msg : "the dialog was refused";
    }
    result->callbackCount.fetch_add(1, std::memory_order_release);
}

// How long a dialog that has already answered once is given to answer again.
// Any second callback is delivered from the same place as the first and
// arrives immediately; this is a bound, not a poll interval.
constexpr Uint64 kExtraCallbackGraceMs = 500;

// One open SDL file dialog, polled until it has answered.
//
// An error answers once, and waiting for a second answer that is not coming is
// a window that never comes back. SDL calls back with a null `filelist` when it
// refuses the request, and on Windows the wait wants two callbacks; one bad
// filter string therefore used to hang the application with its last frame on
// the screen and no dialog to close. The second callback is still waited for,
// but the wait is bounded, and the reason is logged.
//
// A refusal is NOT a cancel: SDL hands over an empty list for a cancel and a
// null one for a refusal.
//
// SDL holds the result's address until its last callback: an answer is the
// last, a refusal on Windows may be followed by one more. A pending dialog
// dropped before that (a refusal given up on after the grace) leaves its small
// result behind rather than freeing memory SDL may yet write.
class SdlPendingDialog final : public DialogBackend::PendingFileDialog {
public:
    DialogResult* result = new DialogResult();
    ~SdlPendingDialog() override {
        if (result->haveResult.load(std::memory_order_acquire) ||
            result->callbackCount.load(std::memory_order_acquire) >= kMaxDialogCallbacks)
            delete result;
    }
    bool poll(bool& ok, std::vector<std::string>& picked, std::string& refusal) override {
        // On non-SDL window systems (Wayland/browl), nothing else calls
        // SDL_PumpEvents(), which is what drives SDL_DBus_PumpEvents() for
        // xdg-desktop-portal dialog responses. When SDL_INIT_VIDEO is up, the
        // SDL event loop already pumps every frame.
        if (!SDL_WasInit(SDL_INIT_VIDEO)) SDL_PumpEvents();
        const bool have = result->haveResult.load(std::memory_order_acquire);
        const int count = result->callbackCount.load(std::memory_order_acquire);
        bool refused = !have && count >= kMaxDialogCallbacks;
        if (!have && !refused && count > 0) {
            const Uint64 now = SDL_GetTicks();
            if (!answeredAt) {
                answeredAt = now;
                LOG_WARN("dialog: refused — %s", result->error.c_str());
            } else if (now - answeredAt >= kExtraCallbackGraceMs) {
                refused = true;
            }
        }
        if (have) {
            ok = true;
            picked = result->files;
            return true;
        }
        if (refused) {
            ok = false;
            refusal = "file dialog refused: " + (result->error.empty() ? std::string("unknown reason") : result->error);
            return true;
        }
        return false;
    }

private:
    Uint64 answeredAt = 0;
};

enum : int { kBtnCancel = 0, kBtnOk = 1 };

#if defined(__linux__)
bool onPath(const char* program) {
    const char* path = std::getenv("PATH");
    if (!path) return false;
    std::string dirs(path);
    size_t at = 0;
    while (at <= dirs.size()) {
        size_t colon = dirs.find(':', at);
        if (colon == std::string::npos) colon = dirs.size();
        const std::string dir = dirs.substr(at, colon - at);
        at = colon + 1;
        if (dir.empty()) continue;
        if (::access((dir + "/" + program).c_str(), X_OK) == 0) return true;
    }
    return false;
}

// Whether SDL can show a message box here without crashing. On Linux SDL's
// message box is zenity (its Wayland driver's, which bro's own Wayland
// window system reaches through SDL's bootstrap drivers too) or its X11 one;
// without zenity and with no X server (a Wayland-only session such as
// helm's) SDL ends in X11_ShowMessageBox, which crashes rather than failing.
bool messageBoxAvailable() {
    if (onPath("zenity")) return true;
    const char* display = std::getenv("DISPLAY");
    return display && *display;
}
#else
bool messageBoxAvailable() { return true; }
#endif

class SdlDialogs final : public DialogBackend {
public:
    std::optional<bool> messageBox(Window* parent, const std::string& message,
                                   bool withCancel) override {
        SDL_MessageBoxButtonData buttons[2];
        int nButtons = 0;
        if (withCancel) {
            buttons[nButtons++] = {SDL_MESSAGEBOX_BUTTON_ESCAPEKEY_DEFAULT, kBtnCancel, "Cancel"};
        }
        buttons[nButtons++] = {SDL_MESSAGEBOX_BUTTON_RETURNKEY_DEFAULT, kBtnOk, "OK"};

        SDL_MessageBoxData data{};
        data.flags = SDL_MESSAGEBOX_INFORMATION;
        data.window = sdlWindowOf(parent);
        data.title = "";
        data.message = message.c_str();
        data.numbuttons = nButtons;
        data.buttons = buttons;

        if (!messageBoxAvailable()) {
            LOG_WARN("[dialog] no message box here (SDL needs zenity on Linux, or an X "
                     "display): %s",
                     message.c_str());
            return std::nullopt;
        }
        int pressed = kBtnCancel;
        const bool shown = SDL_ShowMessageBox(&data, &pressed);
        // Closed by Dialogs::cancelBlocking: a Cancel, whatever SDL made of it.
        if (Dialogs::blockingCancelRequested()) return false;
        if (!shown) {
            LOG_WARN("[dialog] message box unavailable: %s", SDL_GetError());
            return std::nullopt;
        }
        return pressed == kBtnOk;
    }

    bool fileDialog(Window* parent, const FileDialogRequest& request,
                    std::vector<std::string>& picked, std::string& refusal) override {
        // Block until it has answered. The script that asked is on the stack,
        // so nothing of the page runs meanwhile; the next frame's clock step
        // covers the wait (the *Async dialogs keep the frames going).
        const std::unique_ptr<PendingFileDialog> pending = openFileDialog(parent, request);
        bool ok = false;
        while (!pending->poll(ok, picked, refusal)) {
            // **An interrupt is an answer: a cancel.** SIGTERM or Ctrl+C with a
            // dialog up used to set the flag and wait on, the dialog open and the
            // process with it, until a second signal forced an exit with no
            // teardown. The page gets a cancel and the frame loop then stops as it
            // would have; SDL's late answer lands in the result left behind.
            // SDL turns SIGTERM into a quit event, which the frame loop reads and
            // nothing reads while this waits, so the queue is looked at too and
            // the event left there for the frame loop to stop on.
            if (util::interrupted() || SDL_HasEvent(SDL_EVENT_QUIT)) {
                LOG_INFO("dialog: given up as a cancel — the process is stopping");
                picked.clear();
                return true;
            }
            // `bro-ctl pick --cancel` with it up (Dialogs::cancelBlocking): a
            // cancel. On macOS the panel was closed too; elsewhere the system's
            // window may stay until it is closed, and its answer is dropped.
            if (Dialogs::blockingCancelRequested()) {
                LOG_INFO("dialog: cancelled by the control socket");
                picked.clear();
                return true;
            }
            SDL_PumpEvents();
            SDL_Delay(8);
        }
        return ok;
    }

    void cancelOpen(Window* parent) override {
#ifdef __APPLE__
        sdlMacCancelDialog(sdlWindowOf(parent));
#else
        (void)parent;
#endif
    }

    std::unique_ptr<PendingFileDialog> openFileDialog(Window* parent, const FileDialogRequest& request) override {
        std::vector<SDL_DialogFileFilter> filters;
        filters.reserve(request.filters.size());
        for (const auto& f : request.filters) filters.push_back({f.name.c_str(), f.pattern.c_str()});
        const SDL_DialogFileFilter* filterData = filters.empty() ? nullptr : filters.data();
        const int filterCount = static_cast<int>(filters.size());
        const char* defaultLoc =
            request.defaultLocation.empty() ? nullptr : request.defaultLocation.c_str();
        SDL_Window* window = sdlWindowOf(parent);

        auto pending = std::make_unique<SdlPendingDialog>();
        DialogResult* result = pending->result;
        switch (request.kind) {
            case FileDialogKind::OpenFile:
                SDL_ShowOpenFileDialog(dialogCallback, result, window, filterData, filterCount,
                                       nullptr, request.allowMultiple);
                break;
            case FileDialogKind::OpenFolder:
                SDL_ShowOpenFolderDialog(dialogCallback, result, window, defaultLoc,
                                         request.allowMultiple);
                break;
            case FileDialogKind::SaveFile:
                SDL_ShowSaveFileDialog(dialogCallback, result, window, filterData, filterCount,
                                       defaultLoc);
                break;
        }
        return pending;
    }
};

} // namespace

DialogBackend& sdlDialogs() {
    static SdlDialogs d;
    return d;
}

} // namespace bro::platform
