// Input: a client's mouse, keys, touches and text go in where the window's
// do, so hover, focus, clicks, editing and default actions are the engine's.

#include "cdp/cdp_host.h"

#include "engine/engine.h"
#include "engine/key_mapping.h"
#include "engine/settings.h"
#include "engine/touch_input.h"
#include "platform/keys.h"
#include "platform/wheel.h"

#include <map>

namespace bro::cdp {

namespace {

// CDP's modifier bits.
constexpr int kAlt = 1, kCtrl = 2, kMeta = 4, kShift = 8;

int modsOf(const CallPtr& c) {
    const int m = static_cast<int>(c->num("modifiers"));
    int out = 0;
    if (m & kAlt) out |= static_cast<int>(platform::kmod::LAlt);
    if (m & kCtrl) out |= static_cast<int>(platform::kmod::LCtrl);
    if (m & kMeta) out |= static_cast<int>(platform::kmod::LGui);
    if (m & kShift) out |= static_cast<int>(platform::kmod::LShift);
    return out;
}

// The window's numbering (1 left, 2 middle, 3 right, 4 back, 5 forward).
int buttonOf(const std::string& name) {
    static const std::map<std::string, int> buttons = {
        {"left", 1}, {"middle", 2}, {"right", 3}, {"back", 4}, {"forward", 5}};
    const auto it = buttons.find(name);
    return it == buttons.end() ? 0 : it->second;
}

// Client coordinates to the window's: the page starts below a menu bar.
struct Point {
    float x, y;
};
Point windowPoint(engine::Engine& e, double x, double y) {
    return {static_cast<float>(x) + static_cast<float>(e.contentLeft()),
            static_cast<float>(y) + static_cast<float>(e.contentTop())};
}

void moveTo(engine::Engine& e, Point p) {
    const float dx = p.x - e.getLastMouseX(), dy = p.y - e.getLastMouseY();
    if (dx != 0 || dy != 0) e.handleMouseMove(p.x, p.y, dx, dy);
}

void dispatchMouse(Host& h, const CallPtr& c) {
    engine::Engine& e = h.engine();
    const std::string type = c->str("type");
    if (!c->param("x").isNumber() || !c->param("y").isNumber())
        return h.fail(c, kInvalidParams, "Invalid parameters: x and y are numbers");
    const Point p = windowPoint(e, c->num("x"), c->num("y"));
    // What the calls before did to the page is not drawn yet, and is there to hit.
    if (e.document()) e.flushLayoutForRead(e.document());
    if (type == "mouseMoved") {
        moveTo(e, p);
    } else if (type == "mousePressed" || type == "mouseReleased") {
        const int button = buttonOf(c->str("button", "none"));
        if (button == 0) return h.fail(c, kInvalidParams, "Invalid parameters: which button?");
        moveTo(e, p);
        if (type == "mousePressed") e.handleMouseDown(p.x, p.y, button);
        else e.handleMouseUp(p.x, p.y, button);
    } else if (type == "mouseWheel") {
        moveTo(e, p);
        // The engine counts in the wheel's detents, up and right positive.
        const float speed = e.settings() ? e.settings()->input().scrollSpeed : 48.0f;
        const float px = platform::wheelDeltaToPixels(1.0f, speed > 0 ? speed : 48.0f);
        e.handleWheel(p.x, p.y, static_cast<float>(c->num("deltaX")) / px, static_cast<float>(-c->num("deltaY")) / px);
    } else {
        return h.fail(c, kInvalidParams, "Unexpected event type '" + type + "'");
    }
    h.reply(c);
}

bool isTyped(const std::string& text) {
    return !text.empty() && static_cast<unsigned char>(text[0]) >= 0x20 && text[0] != 0x7f;
}

void dispatchKey(Host& h, const CallPtr& c) {
    engine::Engine& e = h.engine();
    const std::string type = c->str("type"), text = c->str("text");
    if (type != "keyDown" && type != "rawKeyDown" && type != "keyUp" && type != "char")
        return h.fail(c, kInvalidParams, "Unexpected event type '" + type + "'");
    if (type != "char") {
        int32_t keycode = 0, scancode = 0;
        const std::string code = c->str("code"), key = c->str("key");
        const bool known = (!code.empty() && engine::webKeyToKeycode(code, keycode, scancode)) ||
                           (!key.empty() && engine::webKeyToKeycode(key, keycode, scancode));
        const int mods = modsOf(c);
        if (known && type == "keyUp") e.handleKeyUp(keycode, scancode, mods, false);
        else if (known) e.handleKeyDown(keycode, scancode, mods, c->flag("autoRepeat"));
    }
    // Enter, Tab and Backspace carry a control character: their keydown did it.
    if (type != "keyUp" && isTyped(text)) e.handleTextInput(text);
    h.reply(c);
}

void dispatchTouch(Host& h, const CallPtr& c) {
    // Where each finger was last: a touchEnd says only which are left.
    static std::map<uint64_t, Point> fingers;
    engine::Engine& e = h.engine();
    const std::string type = c->str("type");
    if (type != "touchStart" && type != "touchMove" && type != "touchEnd" && type != "touchCancel")
        return h.fail(c, kInvalidParams, "Unexpected event type '" + type + "'");
    struct Touch {
        Point at;
        float force;
    };
    std::map<uint64_t, Touch> now;
    uint64_t next = 0;
    for (const JsonValue& t : c->param("touchPoints").array) {
        const uint64_t id = t.get("id").isNumber() ? static_cast<uint64_t>(t.get("id").number) : next;
        next = id + 1;
        now[id] = {windowPoint(e, t.get("x").number, t.get("y").number),
                   t.get("force").isNumber() ? static_cast<float>(t.get("force").number) : 1.0f};
    }
    if (e.document()) e.flushLayoutForRead(e.document());
    engine::TouchInput& touch = e.touch();
    if (type == "touchStart" || type == "touchMove") {
        for (const auto& [id, t] : now) {
            const auto was = fingers.find(id);
            if (was == fingers.end()) touch.down(id, t.at.x, t.at.y, t.force);
            else if (was->second.x != t.at.x || was->second.y != t.at.y) touch.move(id, t.at.x, t.at.y, t.force);
            fingers[id] = t.at;
        }
    } else {
        for (auto it = fingers.begin(); it != fingers.end();) {
            if (type == "touchEnd" && now.count(it->first)) {
                ++it;
                continue;
            }
            const auto [id, at] = *it;
            it = fingers.erase(it);
            if (type == "touchEnd") touch.up(id, at.x, at.y);
            else touch.cancel(id, at.x, at.y);
        }
    }
    h.reply(c);
}

}  // namespace

void registerInputMethods(Host& h) {
    h.on("Input.dispatchMouseEvent", dispatchMouse);
    h.on("Input.dispatchKeyEvent", dispatchKey);
    h.on("Input.dispatchTouchEvent", dispatchTouch);
    h.on("Input.insertText", [](Host& h, const CallPtr& c) {
        h.engine().handleTextInput(c->str("text"));
        h.reply(c);
    });
    h.on("Input.imeSetComposition", [](Host& h, const CallPtr& c) {
        const int from = static_cast<int>(c->num("selectionStart")), to = static_cast<int>(c->num("selectionEnd"));
        h.engine().handleTextEditing(c->str("text"), from, to - from);
        h.reply(c);
    });
    h.accept({"Input.setInterceptDrags"});
}

}  // namespace bro::cdp
