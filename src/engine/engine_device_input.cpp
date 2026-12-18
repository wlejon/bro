// Input from a device bro's platform layer does not own — a remote viewer
// (bro.remote) — given as such a device reports it (evdev codes, frame
// pixels), and routed as local input is. Under DRM it becomes the libinput
// path's own DrmInputEvent, built by the seat's DrmInputPlatform so the
// modifiers and the pointer are the seat's, and goes through
// dispatchDrmInput: global hotkeys, the shell or a client window. A desktop
// shell over a system compositor (Windows) sends it into the OS's input
// stream instead (platform/desktop_session.h). Elsewhere (windowed, headless)
// it goes to the handle* entry points, with a key's text derived as the DRM
// path derives it.
#include "engine/engine.h"
#include "engine/engine_impl.h"
#include "engine/engine_drm.h"
#include "engine/key_mapping.h"
#include "platform/desktop_hotkeys.h"
#include "platform/evdev_keymap.h"
#include "platform/keyboard.h"
#include "platform/keys.h"

#include <algorithm>
#include <cmath>

#if defined(_WIN32)
#include "platform/desktop_session.h"
#endif

#ifdef __linux__
#include "platform/drm_input.h"
#endif
#if BRO_HAVE_WAYLAND_SERVER
#include "compositor/wayland_compositor.h"
#endif

namespace bro::engine {

namespace {

// Frame pixels to the CSS px input is handled in.
float toCss(float framePx, int cssExtent, int frameExtent) {
    if (cssExtent <= 0 || frameExtent <= 0) return framePx;
    return framePx * static_cast<float>(cssExtent) / static_cast<float>(frameExtent);
}

}  // namespace

void Engine::injectDeviceInput(const DeviceInput& in) {
    using Kind = DeviceInput::Kind;
    const float cssX = toCss(in.x, impl_->viewportWidth_, framePixelWidth());
    const float cssY = toCss(in.y, impl_->viewportHeight_, framePixelHeight());

#ifdef __linux__
    if (impl_->displayMode_ == DisplayMode::Drm && impl_->drmCtx_ && impl_->drmCtx_->input) {
        // DrmInputPlatform's screen is the viewport (engine_init_drm.cpp).
        platform::DrmInputPlatform& seat = *impl_->drmCtx_->input;
        switch (in.kind) {
            case Kind::Key: impl_->dispatchDrmInput(seat.keyEvent(in.code, in.pressed)); break;
            case Kind::Motion: impl_->dispatchDrmInput(seat.pointerMotionAbsolute(cssX, cssY)); break;
            case Kind::RelativeMotion:
                impl_->dispatchDrmInput(seat.pointerMotion(toCss(in.x, impl_->viewportWidth_, framePixelWidth()),
                                                    toCss(in.y, impl_->viewportHeight_, framePixelHeight())));
                break;
            case Kind::Button: impl_->dispatchDrmInput(seat.buttonEvent(in.code, in.pressed)); break;
            case Kind::Wheel:
                // libinput reports a wheel in degrees, 15 to a detent.
                impl_->dispatchDrmInput(seat.wheelEvent(static_cast<float>(in.wheelX) * 15.0f / 120.0f,
                                                 static_cast<float>(in.wheelY) * 15.0f / 120.0f));
                break;
        }
        return;
    }
#endif

#if defined(_WIN32)
    // The session's shell over DWM: into the OS's input stream, so global
    // hotkeys and other apps' windows see it as the DRM seat's input is seen.
    // Frame pixels are the window's client pixels.
    if (impl_->desktopShell_) {
        namespace pd = platform::desktop;
        int ox = 0, oy = 0, cw = 0, ch = 0;
        pd::clientRectOnScreen(impl_->window_.get(), ox, oy, cw, ch);
        switch (in.kind) {
            case Kind::Key: pd::sendKey(in.code, in.pressed); break;
            case Kind::Motion:
                pd::sendPointerTo(ox + static_cast<int>(std::lround(in.x)), oy + static_cast<int>(std::lround(in.y)));
                break;
            case Kind::RelativeMotion:
                pd::sendPointerBy(static_cast<int>(std::lround(in.x)), static_cast<int>(std::lround(in.y)));
                break;
            case Kind::Button: pd::sendButton(in.code, in.pressed); break;
            case Kind::Wheel: pd::sendWheel(in.wheelX, in.wheelY); break;
        }
        return;
    }
#endif

    switch (in.kind) {
        case Kind::Key: {
            namespace psc = platform::sc;
            namespace kmod = platform::kmod;
            const platform::Scancode scancode = platform::evdevKeyToScancode(in.code);
            if (scancode == psc::Unknown) return;
            auto track = [&](platform::KeyMods bit) {
                if (in.pressed) impl_->input_.deviceInputMods |= bit;
                else impl_->input_.deviceInputMods &= ~bit;
            };
            if (scancode == psc::LShift || scancode == psc::RShift) track(kmod::Shift);
            else if (scancode == psc::LCtrl || scancode == psc::RCtrl) track(kmod::Ctrl);
            else if (scancode == psc::LAlt || scancode == psc::RAlt) track(kmod::Alt);
            else if (scancode == psc::LGui || scancode == psc::RGui) track(kmod::Gui);
            deliverDocumentKey(scancode, in.pressed, false);
            break;
        }
        case Kind::Motion:
            handleMouseMove(cssX, cssY, cssX - impl_->input_.lastMouseX, cssY - impl_->input_.lastMouseY);
            break;
        case Kind::RelativeMotion:
            // The pointer stays put (a page holding pointer lock reads the
            // movement); unlocked, it moves by the delta.
            if (impl_->input_.lockedElement.get()) {
                handleMouseMove(impl_->input_.lastMouseX, impl_->input_.lastMouseY, cssX, cssY);
            } else {
                const float x = std::clamp(impl_->input_.lastMouseX + cssX, 0.0f, float(std::max(0, impl_->viewportWidth_ - 1)));
                const float y = std::clamp(impl_->input_.lastMouseY + cssY, 0.0f, float(std::max(0, impl_->viewportHeight_ - 1)));
                handleMouseMove(x, y, cssX, cssY);
            }
            break;
        case Kind::Button: {
            const int button = platform::evdevButtonToMouseButton(in.code);
            if (in.pressed) handleMouseDown(impl_->input_.lastMouseX, impl_->input_.lastMouseY, button);
            else handleMouseUp(impl_->input_.lastMouseX, impl_->input_.lastMouseY, button);
            break;
        }
        case Kind::Wheel:
            // The sense handleWheel takes: detents, +y away from the user.
            handleWheel(impl_->input_.lastMouseX, impl_->input_.lastMouseY, static_cast<float>(in.wheelX) / 120.0f,
                        -static_cast<float>(in.wheelY) / 120.0f);
            break;
    }
}

std::string Engine::screenCursorShape() const {
    std::string shape = impl_->input_.resolvedCursor;
#if BRO_HAVE_WAYLAND_SERVER
    // The client's cursor while the pointer is on a client (or a window is
    // being dragged); over the shell, the shell's.
    if (impl_->displayMode_ == DisplayMode::Drm && impl_->drmCtx_ && impl_->drmCtx_->compositor &&
        (impl_->drmCtx_->pointerOnClient || impl_->drmCtx_->compositor->isDragActive() || !isShellApp())) {
        auto c = impl_->drmCtx_->compositor->cursor();
        if (c.hidden) shape = "none";
        else if (!c.shape.empty()) shape = c.shape;
    }
#endif
    return shape;
}

bool Engine::screenPointerLocked() const {
#if BRO_HAVE_WAYLAND_SERVER
    if (impl_->displayMode_ == DisplayMode::Drm && impl_->drmCtx_ && impl_->drmCtx_->compositor && impl_->drmCtx_->pointerOnClient &&
        impl_->drmCtx_->compositor->pointerConstraint() == compositor::WaylandCompositor::PointerConstraint::Locked)
        return true;
#endif
    return impl_->input_.lockedElement.get() != nullptr;
}

// A key to the document with deviceInputMods_ held, its text derived as the
// DRM path derives it.
void Engine::deliverDocumentKey(int32_t scancode, bool pressed, bool repeat) {
    const platform::Keycode keycode = platform::keyboard().eventKeycode(scancode);
    const int code = static_cast<int>(keycode), sc = static_cast<int>(scancode);
    if (!pressed) {
        handleKeyUp(code, sc, impl_->input_.deviceInputMods, false);
        return;
    }
    handleKeyDown(code, sc, impl_->input_.deviceInputMods, repeat);
    if (!platform::hasPrimaryMod(impl_->input_.deviceInputMods)) {
        const std::string webKey = sdlKeycodeToWebKey(code, impl_->input_.deviceInputMods);
        if (webKey.size() == 1) handleTextInput(webKey);
    }
}

void Engine::deliverShellGrabKey(uint32_t evdevCode, bool down, bool repeat, uint32_t mods) {
    namespace kmod = platform::kmod;
    namespace hm = platform::desktop::hotkey_mod;
    const platform::Scancode scancode = platform::evdevKeyToScancode(evdevCode);
    if (scancode == platform::sc::Unknown) return;
    noteUserActivity();
    impl_->input_.deviceInputMods = ((mods & hm::Ctrl) ? kmod::Ctrl : 0) | ((mods & hm::Alt) ? kmod::Alt : 0) |
                       ((mods & hm::Shift) ? kmod::Shift : 0) | ((mods & hm::Meta) ? kmod::Gui : 0);
    deliverDocumentKey(scancode, down, repeat);
}

}  // namespace bro::engine
