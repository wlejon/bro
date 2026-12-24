#include "bronze_host/host_headless_internal.h"
#include "bronze_host/host_builder.h"
#include "engine/engine.h"
#include "engine/game_input.h"
#include "engine/key_mapping.h"
#include "engine/touch_input.h"
#include "engine/window_host.h"
#include "platform/keyboard.h"
#include <algorithm>
#include <string>
#include <vector>

namespace bro::bronze_host {

namespace {

// The last point a script moved the pointer to. While the pointer is locked
// the engine holds its position at the lock point, so a scripted move's
// motion is measured from the script's previous point, as a real mouse's
// relative motion would be, not from where the lock was taken.
struct { float x = 0, y = 0; bool set = false; } g_scriptPointer;

void scriptedMouseMove(engine::Engine& engine, float x, float y) {
    const bool fromScript = engine.hasPointerLock() && g_scriptPointer.set;
    const float px = fromScript ? g_scriptPointer.x : engine.getLastMouseX();
    const float py = fromScript ? g_scriptPointer.y : engine.getLastMouseY();
    engine.handleMouseMove(x, y, x - px, y - py);
    g_scriptPointer = {x, y, true};
}

int scancodeForKeycode(int keycode) {
    if (keycode == 0) return 0;
    return static_cast<int>(platform::keyboard().scancodeFromKey(
        static_cast<platform::Keycode>(keycode), nullptr));
}

// The modifiers as a KeyboardEvent names them: { ctrlKey, shiftKey, altKey,
// metaKey, repeat }.
int modifiersOf(Value v, bool& repeat) {
    const Rooted o(v);
    const auto on = [&](const char* name) { return ev::toBool(ev::getProperty(o, name)); };
    repeat = on("repeat");
    return (on("ctrlKey") ? platform::kmod::LCtrl : 0) | (on("shiftKey") ? platform::kmod::LShift : 0) |
           (on("altKey") ? platform::kmod::LAlt : 0) | (on("metaKey") ? platform::kmod::LGui : 0);
}

// keyDown/keyUp's first argument: a keycode, or a name — a KeyboardEvent.code
// ("KeyA", "MediaPlayPause"), a KeyboardEvent.key ("Enter", "MediaTrackNext",
// "AudioVolumeUp") or one character. A name fills in the scancode too.
bool keyArg(Value v, int& keycode, int& scancode) {
    if (ev::isString(v)) {
        int32_t kc = 0, sc = 0;
        if (!engine::webKeyToKeycode(ev::toUtf8(v), kc, sc)) return false;
        keycode = kc;
        scancode = sc;
        return true;
    }
    keycode = satCast<int>(ev::toDouble(v));
    scancode = 0;
    return true;
}

int gamepadResolveIndex(Value arg, int (*fromName)(const std::string&)) {
    if (ev::isString(arg)) {
        std::string s = ev::toUtf8(arg);
        return fromName(s);
    }
    if (ev::isNumber(arg)) {
        return satCast<int>(ev::toDouble(arg));
    }
    return -1;
}

} // namespace

void installHeadlessInput(engine::Engine& engine) {
    // The registration defines the global object's property too.
    auto regBoth = [](const char* name, Value valIn) {
        const Rooted val(valIn);
        ev::registerGlobal(name, val);
    };

    // -----------------------------------------------------------------------
    // Mouse
    // -----------------------------------------------------------------------

    // mouseDown(x, y [, button, windowId])
    regBoth("mouseDown", ev::makeFunction(
        [&engine](Value, std::span<const Value> a) -> Value {
            if (a.size() < 2) return ev::throwTypeError("mouseDown(x, y [, button, windowId]) requires x and y");
            double x = ev::toDouble(a[0]);
            double y = ev::toDouble(a[1]);
            int btn = a.size() > 2 && !ev::isUndefined(a[2]) ? satCast<int>(ev::toDouble(a[2])) : 0;
            const uint64_t wid = argWindowId(a, 3);
            const float fy = toWindowY(&engine, y, wid);
            if (wid) engine.hostMouseDown(wid, static_cast<float>(x), fy, domToPlatformButton(btn));
            else engine.handleMouseDown(static_cast<float>(x), fy, domToPlatformButton(btn));
            engine.flush();
            return ev::undefined();
        }, 2, "mouseDown"));

    // mouseUp(x, y [, button, windowId])
    regBoth("mouseUp", ev::makeFunction(
        [&engine](Value, std::span<const Value> a) -> Value {
            if (a.size() < 2) return ev::throwTypeError("mouseUp(x, y [, button, windowId]) requires x and y");
            double x = ev::toDouble(a[0]);
            double y = ev::toDouble(a[1]);
            int btn = a.size() > 2 && !ev::isUndefined(a[2]) ? satCast<int>(ev::toDouble(a[2])) : 0;
            const uint64_t wid = argWindowId(a, 3);
            const float fy = toWindowY(&engine, y, wid);
            if (wid) engine.hostMouseUp(wid, static_cast<float>(x), fy, domToPlatformButton(btn));
            else engine.handleMouseUp(static_cast<float>(x), fy, domToPlatformButton(btn));
            engine.flush();
            return ev::undefined();
        }, 2, "mouseUp"));

    // mouseMove(x, y [, windowId])
    regBoth("mouseMove", ev::makeFunction(
        [&engine](Value, std::span<const Value> a) -> Value {
            if (a.size() < 2) return ev::throwTypeError("mouseMove(x, y [, windowId]) requires x and y");
            double x = ev::toDouble(a[0]);
            double y = ev::toDouble(a[1]);
            const uint64_t wid = argWindowId(a, 2);
            float fx = static_cast<float>(x), fy = toWindowY(&engine, y, wid);
            if (wid) {
                auto* h = engine.windowHosts().byId(wid);
                float lx = h ? h->lastMouseX : fx, ly = h ? h->lastMouseY : fy;
                engine.hostMouseMove(wid, fx, fy, fx - lx, fy - ly);
            } else {
                scriptedMouseMove(engine, fx, fy);
            }
            engine.flush();
            return ev::undefined();
        }, 2, "mouseMove"));

    // mouseMoveBy(dx, dy [, windowId])
    regBoth("mouseMoveBy", ev::makeFunction(
        [&engine](Value, std::span<const Value> a) -> Value {
            if (a.size() < 2) return ev::throwTypeError("mouseMoveBy(dx, dy [, windowId]) requires dx and dy");
            float dx = static_cast<float>(ev::toDouble(a[0]));
            float dy = static_cast<float>(ev::toDouble(a[1]));
            const uint64_t wid = argWindowId(a, 2);
            if (wid) {
                auto* h = engine.windowHosts().byId(wid);
                float lx = h ? h->lastMouseX : 0.0f, ly = h ? h->lastMouseY : 0.0f;
                engine.hostMouseMove(wid, lx + dx, ly + dy, dx, dy);
            } else if (engine.hasPointerLock()) {
                engine.handleMouseMove(engine.getLastMouseX(), engine.getLastMouseY(), dx, dy);
            } else {
                const float nx = std::clamp(engine.getLastMouseX() + dx, 0.0f,
                                            float(std::max(0, engine.viewportWidth() - 1)));
                const float ny = std::clamp(engine.getLastMouseY() + dy, 0.0f,
                                            float(std::max(0, engine.viewportHeight() - 1)));
                engine.handleMouseMove(nx, ny, dx, dy);
            }
            engine.flush();
            return ev::undefined();
        }, 2, "mouseMoveBy"));

    // currentCursor([windowId])
    regBoth("currentCursor", ev::makeFunction(
        [&engine](Value, std::span<const Value> a) -> Value {
            uint64_t wid = argWindowId(a, 0);
            return ev::fromUtf8(engine.resolvedCursor(wid));
        }, 0, "currentCursor"));

    // shellClaimsPointerAt(x, y) / shellClaimsKeyboard(): the DRM shell host's
    // routing rules (engine/shell_input_rules.cpp), asked of this document.
    regBoth("shellClaimsPointerAt", ev::makeFunction(
        [&engine](Value, std::span<const Value> a) -> Value {
            if (a.size() < 2) return ev::throwTypeError("shellClaimsPointerAt(x, y) requires x and y");
            engine.flush();
            return ev::fromBool(engine.shellClaimsPointerAt(static_cast<float>(ev::toDouble(a[0])),
                                                            static_cast<float>(ev::toDouble(a[1]))));
        }, 2, "shellClaimsPointerAt"));
    // takesPointerAt(x, y) / inputRegion(): where a click-through window
    // (bro.window.clickThrough) takes pointer input, in window coordinates
    // (engine/click_through.cpp, engine/hit_region.h). inputRegion() is
    // computed from the current layout: [{x, y, width, height}, ...].
    regBoth("takesPointerAt", ev::makeFunction(
        [&engine](Value, std::span<const Value> a) -> Value {
            if (a.size() < 2) return ev::throwTypeError("takesPointerAt(x, y) requires x and y");
            engine.flush();
            return ev::fromBool(engine.takesPointerAt(static_cast<float>(ev::toDouble(a[0])),
                                                      static_cast<float>(ev::toDouble(a[1]))));
        }, 2, "takesPointerAt"));
    regBoth("inputRegion", ev::makeFunction(
        [&engine](Value, std::span<const Value>) -> Value {
            engine.flush();
            std::string json = "[";
            for (const auto& r : engine.computeInputRegion()) {
                if (json.size() > 1) json += ',';
                json += "{\"x\":" + std::to_string(r.x) + ",\"y\":" + std::to_string(r.y) +
                        ",\"width\":" + std::to_string(r.w) + ",\"height\":" + std::to_string(r.h) + "}";
            }
            json += "]";
            return ev::parseJson(json).value;
        }, 0, "inputRegion"));
    regBoth("shellClaimsKeyboard", ev::makeFunction(
        [&engine](Value, std::span<const Value>) -> Value {
            return ev::fromBool(engine.shellClaimsKeyboard());
        }, 0, "shellClaimsKeyboard"));

    // hostPointer(type, x, y [, button | wheelDy]): a pointer event through
    // the shell host's input router (engine_drm_input.cpp), as libinput
    // delivers it: type "move" | "down" | "up" | "wheel". With
    // BRO_HEADLESS_COMPOSITOR=1 it reaches client windows and the shell's
    // window frames the way it does on a DRM session. Returns whether the
    // shell document received it.
    regBoth("hostPointer", ev::makeFunction(
        [&engine](Value, std::span<const Value> a) -> Value {
            if (a.size() < 3) return ev::throwTypeError("hostPointer(type, x, y [, button]) requires type, x and y");
            const std::string type = ev::toUtf8(a[0]);
            const float x = static_cast<float>(ev::toDouble(a[1]));
            const float y = static_cast<float>(ev::toDouble(a[2]));
            const double extra = a.size() > 3 && !ev::isUndefined(a[3]) ? ev::toDouble(a[3]) : 0.0;
            const int button = type == "wheel" ? 1 : domToPlatformButton(satCast<int>(extra));
            const bool shell = engine.injectHostPointer(type, x, y, button, type == "wheel" ? static_cast<float>(extra) : 0.0f);
            engine.flush();
            return ev::fromBool(shell);
        }, 3, "hostPointer"));

    // hostCompositorSocket(): the Wayland socket the headless shell host
    // serves (BRO_HEADLESS_COMPOSITOR=1), "" without one.
    regBoth("hostCompositorSocket", ev::makeFunction(
        [&engine](Value, std::span<const Value>) -> Value {
            return ev::fromUtf8(engine.shellCompositorSocket());
        }, 0, "hostCompositorSocket"));

    // click(x, y [, button, windowId])
    regBoth("click", ev::makeFunction(
        [&engine](Value, std::span<const Value> a) -> Value {
            if (a.size() < 2) return ev::throwTypeError("click(x, y [, button, windowId]) requires x and y");
            double x = ev::toDouble(a[0]);
            double y = ev::toDouble(a[1]);
            int btn = a.size() > 2 && !ev::isUndefined(a[2]) ? satCast<int>(ev::toDouble(a[2])) : 0;
            const uint64_t wid = argWindowId(a, 3);
            const float fy = toWindowY(&engine, y, wid);
            int platformButton = domToPlatformButton(btn);
            if (wid) {
                engine.hostMouseDown(wid, static_cast<float>(x), fy, platformButton);
                engine.hostMouseUp(wid, static_cast<float>(x), fy, platformButton);
            } else {
                engine.handleMouseDown(static_cast<float>(x), fy, platformButton);
                engine.handleMouseUp(static_cast<float>(x), fy, platformButton);
            }
            engine.flush();
            return ev::undefined();
        }, 2, "click"));

    // wheel(x, y, dy [, dx, windowId])
    regBoth("wheel", ev::makeFunction(
        [&engine](Value, std::span<const Value> a) -> Value {
            if (a.size() < 3) return ev::throwTypeError("wheel(x, y, dy [, dx, windowId]) requires x, y, dy");
            double x = ev::toDouble(a[0]);
            double y = ev::toDouble(a[1]);
            double dy = ev::toDouble(a[2]);
            double dx = a.size() > 3 && !ev::isUndefined(a[3]) ? ev::toDouble(a[3]) : 0.0;
            const uint64_t wid = argWindowId(a, 4);
            const float fy = toWindowY(&engine, y, wid);
            // The engine takes the platform's sense: +dy away from the user
            // (scroll up), +dx toward the right. The script's deltas are the
            // DOM's (+deltaY down, +deltaX right), so only y flips.
            if (wid) engine.hostWheel(wid, static_cast<float>(x), fy,
                                      static_cast<float>(dx), static_cast<float>(-dy));
            else engine.handleWheel(static_cast<float>(x), fy,
                                    static_cast<float>(dx), static_cast<float>(-dy));
            engine.flush();
            return ev::undefined();
        }, 3, "wheel"));

    // -----------------------------------------------------------------------
    // Touch
    // -----------------------------------------------------------------------

    // touchDown(id, x, y [, pressure])
    regBoth("touchDown", ev::makeFunction(
        [&engine](Value, std::span<const Value> a) -> Value {
            if (a.size() < 3) return ev::throwTypeError("touchDown(id, x, y [, pressure]) requires id, x, y");
            int64_t id = satCast<int64_t>(ev::toDouble(a[0]));
            double x = ev::toDouble(a[1]);
            double y = ev::toDouble(a[2]);
            double pressure = a.size() > 3 && !ev::isUndefined(a[3]) ? ev::toDouble(a[3]) : 1.0;
            engine.touch().down(static_cast<uint64_t>(id), static_cast<float>(x),
                                toScreenY(&engine, y), static_cast<float>(pressure));
            engine.flush();
            return ev::undefined();
        }, 3, "touchDown"));

    // touchMove(id, x, y [, pressure])
    regBoth("touchMove", ev::makeFunction(
        [&engine](Value, std::span<const Value> a) -> Value {
            if (a.size() < 3) return ev::throwTypeError("touchMove(id, x, y [, pressure]) requires id, x, y");
            int64_t id = satCast<int64_t>(ev::toDouble(a[0]));
            double x = ev::toDouble(a[1]);
            double y = ev::toDouble(a[2]);
            double pressure = a.size() > 3 && !ev::isUndefined(a[3]) ? ev::toDouble(a[3]) : 1.0;
            engine.touch().move(static_cast<uint64_t>(id), static_cast<float>(x),
                                toScreenY(&engine, y), static_cast<float>(pressure));
            engine.flush();
            return ev::undefined();
        }, 3, "touchMove"));

    // touchUp(id, x, y)
    regBoth("touchUp", ev::makeFunction(
        [&engine](Value, std::span<const Value> a) -> Value {
            if (a.size() < 3) return ev::throwTypeError("touchUp(id, x, y) requires id, x, y");
            int64_t id = satCast<int64_t>(ev::toDouble(a[0]));
            double x = ev::toDouble(a[1]);
            double y = ev::toDouble(a[2]);
            engine.touch().up(static_cast<uint64_t>(id), static_cast<float>(x), toScreenY(&engine, y));
            engine.flush();
            return ev::undefined();
        }, 3, "touchUp"));

    // touchCancel(id, x, y)
    regBoth("touchCancel", ev::makeFunction(
        [&engine](Value, std::span<const Value> a) -> Value {
            if (a.size() < 3) return ev::throwTypeError("touchCancel(id, x, y) requires id, x, y");
            int64_t id = satCast<int64_t>(ev::toDouble(a[0]));
            double x = ev::toDouble(a[1]);
            double y = ev::toDouble(a[2]);
            engine.touch().cancel(static_cast<uint64_t>(id), static_cast<float>(x), toScreenY(&engine, y));
            engine.flush();
            return ev::undefined();
        }, 3, "touchCancel"));

    // -----------------------------------------------------------------------
    // Keyboard
    // -----------------------------------------------------------------------

    // keyDown(keycode [, scancode, mod, repeat, windowId])
    regBoth("keyDown", ev::makeFunction(
        [&engine](Value, std::span<const Value> a) -> Value {
            if (a.empty()) return ev::throwTypeError("keyDown(keycode [, scancode, mod, repeat, windowId])");
            int keycode = 0, scancode = 0;
            if (!keyArg(a[0], keycode, scancode)) return ev::throwTypeError("keyDown: no key has that name");
            if (a.size() > 1 && !ev::isUndefined(a[1]) && !ev::isObject(a[1]) && ev::toDouble(a[1]) != 0) {
                scancode = satCast<int>(ev::toDouble(a[1]));
            }
            int mod = a.size() > 2 && !ev::isUndefined(a[2]) ? satCast<int>(ev::toDouble(a[2])) : 0;
            bool repeat = a.size() > 3 && !ev::isUndefined(a[3]) ? ev::toBool(a[3]) : false;
            if (a.size() > 1 && ev::isObject(a[1])) mod = modifiersOf(a[1], repeat);
            if (scancode == 0) scancode = scancodeForKeycode(keycode);

            const uint64_t wid = argWindowId(a, 4);
            if (wid) engine.hostKeyDown(wid, keycode, scancode, mod, repeat);
            else engine.handleKeyDown(keycode, scancode, mod, repeat);
            engine.flush();
            return ev::undefined();
        }, 1, "keyDown"));

    // keyUp(keycode [, scancode, mod, windowId])
    regBoth("keyUp", ev::makeFunction(
        [&engine](Value, std::span<const Value> a) -> Value {
            if (a.empty()) return ev::throwTypeError("keyUp(keycode [, scancode, mod, windowId])");
            int keycode = 0, scancode = 0;
            if (!keyArg(a[0], keycode, scancode)) return ev::throwTypeError("keyUp: no key has that name");
            if (a.size() > 1 && !ev::isUndefined(a[1]) && !ev::isObject(a[1]) && ev::toDouble(a[1]) != 0) {
                scancode = satCast<int>(ev::toDouble(a[1]));
            }
            int mod = a.size() > 2 && !ev::isUndefined(a[2]) ? satCast<int>(ev::toDouble(a[2])) : 0;
            bool repeat = false;
            if (a.size() > 1 && ev::isObject(a[1])) mod = modifiersOf(a[1], repeat);
            if (scancode == 0) scancode = scancodeForKeycode(keycode);

            const uint64_t wid = argWindowId(a, 3);
            if (wid) engine.hostKeyUp(wid, keycode, scancode, mod, false);
            else engine.handleKeyUp(keycode, scancode, mod, false);
            engine.flush();
            return ev::undefined();
        }, 1, "keyUp"));

    // textInput(text [, windowId])
    regBoth("textInput", ev::makeFunction(
        [&engine](Value, std::span<const Value> a) -> Value {
            if (a.empty()) return ev::throwTypeError("textInput(text [, windowId]) requires text");
            std::string text = ev::toUtf8(a[0]);
            const uint64_t wid = argWindowId(a, 1);
            if (wid) engine.hostTextInput(wid, text);
            else engine.handleTextInput(text);
            engine.flush();
            return ev::undefined();
        }, 1, "textInput"));

    // -----------------------------------------------------------------------
    // IME
    // -----------------------------------------------------------------------

    // imeCompose(text [, cursorPos, windowId])
    regBoth("imeCompose", ev::makeFunction(
        [&engine](Value, std::span<const Value> a) -> Value {
            if (a.empty()) return ev::throwTypeError("imeCompose(text [, cursorPos, windowId]) requires text");
            std::string text = ev::toUtf8(a[0]);
            int cursor = a.size() > 1 && !ev::isUndefined(a[1]) ? satCast<int>(ev::toDouble(a[1])) : -1;
            const uint64_t wid = argWindowId(a, 2);
            if (wid) engine.hostTextEditing(wid, text, cursor, 0);
            else engine.handleTextEditing(text, cursor, 0);
            engine.flush();
            return ev::undefined();
        }, 1, "imeCompose"));

    // imeCommit(text [, windowId])
    regBoth("imeCommit", ev::makeFunction(
        [&engine](Value, std::span<const Value> a) -> Value {
            if (a.empty()) return ev::throwTypeError("imeCommit(text [, windowId]) requires text");
            std::string text = ev::toUtf8(a[0]);
            const uint64_t wid = argWindowId(a, 1);
            if (wid) engine.hostTextInput(wid, text);
            else engine.handleTextInput(text);
            engine.flush();
            return ev::undefined();
        }, 1, "imeCommit"));

    // imeCancel([windowId])
    regBoth("imeCancel", ev::makeFunction(
        [&engine](Value, std::span<const Value> a) -> Value {
            const uint64_t wid = argWindowId(a, 0);
            if (wid) engine.hostTextEditing(wid, "", 0, 0);
            else engine.handleTextEditing("", 0, 0);
            engine.flush();
            return ev::undefined();
        }, 0, "imeCancel"));

    // -----------------------------------------------------------------------
    // Clipboard
    // -----------------------------------------------------------------------

    // paste(text)
    regBoth("paste", ev::makeFunction(
        [&engine](Value, std::span<const Value> a) -> Value {
            if (a.empty()) return ev::throwTypeError("paste(text) requires text");
            std::string text = ev::toUtf8(a[0]);
            engine.simulatePaste(text);
            engine.flush();
            return ev::undefined();
        }, 1, "paste"));

    // copy()
    regBoth("copy", ev::makeFunction(
        [&engine](Value, std::span<const Value>) -> Value {
            std::string text = engine.simulateCopy();
            engine.flush();
            return ev::fromUtf8(text);
        }, 0, "copy"));

    // cut()
    regBoth("cut", ev::makeFunction(
        [&engine](Value, std::span<const Value>) -> Value {
            std::string text = engine.simulateCut();
            engine.flush();
            return ev::fromUtf8(text);
        }, 0, "cut"));

    // -----------------------------------------------------------------------
    // Drag & Drop
    // -----------------------------------------------------------------------

    // dropFiles(x, y, paths [, windowId])
    regBoth("dropFiles", ev::makeFunction(
        [&engine](Value, std::span<const Value> a) -> Value {
            if (a.size() < 3) return ev::throwTypeError("dropFiles(x, y, paths [, windowId]) requires x, y, and paths");
            double x = ev::toDouble(a[0]);
            double y = ev::toDouble(a[1]);
            const uint64_t wid = argWindowId(a, 3);
            float fx = static_cast<float>(x), fy = toWindowY(&engine, y, wid);
            if (wid) {
                auto* h = engine.windowHosts().byId(wid);
                float lx = h ? h->lastMouseX : fx, ly = h ? h->lastMouseY : fy;
                engine.hostMouseMove(wid, fx, fy, fx - lx, fy - ly);
            } else {
                scriptedMouseMove(engine, fx, fy);
            }

            std::vector<std::string> paths;
            Value pathsVal = a[2];
            if (ev::isString(pathsVal)) {
                paths.push_back(ev::toUtf8(pathsVal));
            } else if (ev::isObject(pathsVal)) {
                ev::Persistent p(pathsVal);
                Value lenVal = ev::getProperty(p.get(), "length");
                uint32_t len = satCast<uint32_t>(ev::toDouble(lenVal));
                for (uint32_t i = 0; i < len; ++i) {
                    paths.push_back(ev::toUtf8(ev::getElement(p.get(), i)));
                }
            }

            if (!paths.empty()) {
                if (wid) engine.hostDropFile(wid, paths, fx, fy);
                else engine.handleDropFile(paths, fx, fy);
            }
            engine.flush();
            return ev::undefined();
        }, 3, "dropFiles"));

    // dropText(x, y, text [, windowId])
    regBoth("dropText", ev::makeFunction(
        [&engine](Value, std::span<const Value> a) -> Value {
            if (a.size() < 3) return ev::throwTypeError("dropText(x, y, text [, windowId]) requires x, y, and text");
            double x = ev::toDouble(a[0]);
            double y = ev::toDouble(a[1]);
            std::string text = ev::toUtf8(a[2]);
            const uint64_t wid = argWindowId(a, 3);
            float fx = static_cast<float>(x), fy = toWindowY(&engine, y, wid);
            if (wid) {
                auto* h = engine.windowHosts().byId(wid);
                float lx = h ? h->lastMouseX : fx, ly = h ? h->lastMouseY : fy;
                engine.hostMouseMove(wid, fx, fy, fx - lx, fy - ly);
                engine.hostDropText(wid, text, fx, fy);
            } else {
                scriptedMouseMove(engine, fx, fy);
                engine.handleDropText(text, fx, fy);
            }
            engine.flush();
            return ev::undefined();
        }, 3, "dropText"));

    // -----------------------------------------------------------------------
    // Gamepad
    // -----------------------------------------------------------------------

    // gamepadConnect([id])
    regBoth("gamepadConnect", ev::makeFunction(
        [&engine](Value, std::span<const Value> a) -> Value {
            std::string id = a.size() > 0 && !ev::isUndefined(a[0]) ? ev::toUtf8(a[0]) : "Virtual Gamepad";
            int idx = engine.gameInput().gamepadConnectVirtual(id);
            return ev::fromDouble(idx);
        }, 0, "gamepadConnect"));

    // gamepadDisconnect(index)
    regBoth("gamepadDisconnect", ev::makeFunction(
        [&engine](Value, std::span<const Value> a) -> Value {
            if (a.empty()) return ev::throwTypeError("gamepadDisconnect(index) requires index");
            int idx = satCast<int>(ev::toDouble(a[0]));
            bool ok = engine.gameInput().gamepadDisconnectVirtual(idx);
            engine.flush();
            if (!ok) return ev::throwTypeError("gamepadDisconnect: no virtual gamepad at index " + std::to_string(idx));
            return ev::undefined();
        }, 1, "gamepadDisconnect"));

    // gamepadButton(index, button, pressed [, value])
    regBoth("gamepadButton", ev::makeFunction(
        [&engine](Value, std::span<const Value> a) -> Value {
            if (a.size() < 3) return ev::throwTypeError("gamepadButton(index, button, pressed [, value])");
            int idx = satCast<int>(ev::toDouble(a[0]));
            int button = gamepadResolveIndex(a[1], engine::gamepadButtonIndex);
            if (button < 0 || button >= engine::kGamepadButtonCount)
                return ev::throwTypeError("gamepadButton: unknown button");
            bool pressed = ev::toBool(a[2]);
            float val = a.size() > 3 && !ev::isUndefined(a[3]) ? static_cast<float>(ev::toDouble(a[3])) : (pressed ? 1.0f : 0.0f);
            bool ok = engine.gameInput().gamepadSetVirtualButton(idx, button, pressed, val);
            engine.flush();
            if (!ok) return ev::throwTypeError("gamepadButton: no virtual gamepad at index " + std::to_string(idx));
            return ev::undefined();
        }, 3, "gamepadButton"));

    // gamepadAxis(index, axis, value)
    regBoth("gamepadAxis", ev::makeFunction(
        [&engine](Value, std::span<const Value> a) -> Value {
            if (a.size() < 3) return ev::throwTypeError("gamepadAxis(index, axis, value)");
            int idx = satCast<int>(ev::toDouble(a[0]));
            int axis = gamepadResolveIndex(a[1], engine::gamepadAxisIndex);
            if (axis < 0 || axis >= engine::kGamepadAxisCount)
                return ev::throwTypeError("gamepadAxis: unknown axis");
            float val = static_cast<float>(ev::toDouble(a[2]));
            bool ok = engine.gameInput().gamepadSetVirtualAxis(idx, axis, val);
            engine.flush();
            if (!ok) return ev::throwTypeError("gamepadAxis: no virtual gamepad at index " + std::to_string(idx));
            return ev::undefined();
        }, 3, "gamepadAxis"));
}

} // namespace bro::bronze_host
