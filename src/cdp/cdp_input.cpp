// Input: a client's mouse, keys, touches and text go in where the window's
// do, so hover, focus, clicks, editing and default actions are the engine's.

#include "cdp/cdp_host.h"

#include "dom/document.h"
#include "dom/drag_data_store.h"
#include "engine/engine.h"
#include "engine/key_mapping.h"
#include "engine/settings.h"
#include "engine/touch_input.h"
#include "engine/window_host.h"
#include "platform/keys.h"
#include "platform/wheel.h"

#include <map>
#include <utility>
#include <vector>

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

// The secondary window the call's session is on, by the engine's id; 0 for the
// app's own.
uint64_t windowOf(Host& h, const CallPtr& c) {
    const WindowPage* w = h.windowOf(c);
    return w ? w->window : 0;
}

void moveIn(engine::Engine& e, uint64_t window, Point p) {
    const engine::WindowHost* host = window ? e.windowHosts().byId(window) : nullptr;
    if (!host) return moveTo(e, p);
    const float dx = p.x - host->lastMouseX, dy = p.y - host->lastMouseY;
    if (dx != 0 || dy != 0) e.hostMouseMove(window, p.x, p.y, dx, dy);
}

void typeText(Host& h, const CallPtr& c, const std::string& text) {
    if (const uint64_t window = windowOf(h, c)) h.engine().hostTextInput(window, text);
    else h.engine().handleTextInput(text);
}

// A client's move that begins a drag: with Input.setInterceptDrags on, the
// client is handed what is dragged and carries it from there.
void moveAndIntercept(Host& h, const CallPtr& c, Point p) {
    engine::Engine& e = h.engine();
    bool wanted = false;
    h.eachSessionAt(h.pageOf(c), {}, [&](Session& s) { wanted = wanted || s.interceptDrags; });
    e.interceptDrags(wanted);
    moveTo(e, p);
    e.interceptDrags(false);
    if (!e.takeHeldDrag()) return;
    const dom::DragDataStore& store = dom::dragDataStore();
    std::string allowed = store.effectAllowed;
    for (char& ch : allowed) ch = static_cast<char>(ch >= 'A' && ch <= 'Z' ? ch - 'A' + 'a' : ch);
    const bool all = allowed == "all" || allowed == "uninitialized";
    const auto may = [&](const char* effect, int bit) { return all || allowed.find(effect) != std::string::npos ? bit : 0; };
    const std::map<std::string, std::string> items(store.data.begin(), store.data.end());  // in order
    const std::string params = object([&](JsonOut& j) {
        j.key("data").beginObject().key("items").beginArray();
        for (const auto& [mime, text] : items)
            j.beginObject().key("mimeType").string(mime).key("data").string(text).endObject();
        j.endArray().key("files").beginArray().endArray();
        j.key("dragOperationsMask").integer(may("copy", 1) | may("link", 2) | may("move", 16)).endObject();
    });
    h.eachSessionAt(h.pageOf(c), {}, [&](Session& s) {
        if (s.interceptDrags) h.eventTo(s, "Input.dragIntercepted", params);
    });
}

void dispatchDrag(Host& h, const CallPtr& c) {
    engine::Engine& e = h.engine();
    const std::string type = c->str("type");
    if (type != "dragEnter" && type != "dragOver" && type != "drop" && type != "dragCancel")
        return h.fail(c, kInvalidParams, "Unexpected event type '" + type + "'");
    if (h.windowOf(c)) return h.fail(c, kServerError, "bro drags in the app's own window only");
    const Point p = windowPoint(e, c->num("x"), c->num("y"));
    if (e.document()) e.flushLayoutForRead(e.document());
    if (type == "dragCancel") {
        e.cancelHeldDrag();
        return h.reply(c);
    }
    const JsonValue& data = c->param("data");
    std::vector<std::string> files;
    for (const JsonValue& f : data.get("files").array) files.push_back(f.string);
    if (!files.empty()) {
        // Files come from outside, and go in where a person drops them.
        if (type == "drop") e.handleDropFile(files, p.x, p.y);
        return h.reply(c);
    }
    if (!e.dragHeld()) {
        // Not one the page began: the client's own data.
        std::vector<std::pair<std::string, std::string>> items;
        for (const JsonValue& i : data.get("items").array) items.emplace_back(i.get("mimeType").string, i.get("data").string);
        e.holdOutsideDrag(items);
    }
    if (type == "drop") e.dropHeldDrag(p.x, p.y);
    else e.moveHeldDrag(p.x, p.y);
    h.reply(c);
}

void dispatchMouse(Host& h, const CallPtr& c) {
    engine::Engine& e = h.engine();
    const std::string type = c->str("type");
    if (!c->param("x").isNumber() || !c->param("y").isNumber())
        return h.fail(c, kInvalidParams, "Invalid parameters: x and y are numbers");
    const uint64_t window = windowOf(h, c);
    const engine::WindowHost* host = window ? e.windowHosts().byId(window) : nullptr;
    if (window && (!host || !host->document)) return h.fail(c, kServerError, "The window has no page now");
    const Point p = window ? Point{static_cast<float>(c->num("x")), static_cast<float>(c->num("y"))}
                           : windowPoint(e, c->num("x"), c->num("y"));
    // What the calls before did to the page is not drawn yet, and is there to hit.
    if (dom::Document* doc = window ? host->document.get() : e.document()) e.flushLayoutForRead(doc);
    if (type == "mouseMoved") {
        if (window) moveIn(e, window, p);
        else moveAndIntercept(h, c, p);
    } else if (type == "mousePressed" || type == "mouseReleased") {
        const int button = buttonOf(c->str("button", "none"));
        if (button == 0) return h.fail(c, kInvalidParams, "Invalid parameters: which button?");
        moveIn(e, window, p);
        const bool down = type == "mousePressed";
        if (window) down ? e.hostMouseDown(window, p.x, p.y, button) : e.hostMouseUp(window, p.x, p.y, button);
        else down ? e.handleMouseDown(p.x, p.y, button) : e.handleMouseUp(p.x, p.y, button);
    } else if (type == "mouseWheel") {
        moveIn(e, window, p);
        // The engine counts in the wheel's detents, up and right positive.
        const float speed = e.settings() ? e.settings()->input().scrollSpeed : 48.0f;
        const float px = platform::wheelDeltaToPixels(1.0f, speed > 0 ? speed : 48.0f);
        const float dx = static_cast<float>(c->num("deltaX")) / px, dy = static_cast<float>(-c->num("deltaY")) / px;
        if (window) e.hostWheel(window, p.x, p.y, dx, dy);
        else e.handleWheel(p.x, p.y, dx, dy);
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
        const uint64_t window = windowOf(h, c);
        if (known && type == "keyUp") {
            if (window) e.hostKeyUp(window, keycode, scancode, mods, false);
            else e.handleKeyUp(keycode, scancode, mods, false);
        } else if (known) {
            if (window) e.hostKeyDown(window, keycode, scancode, mods, c->flag("autoRepeat"));
            else e.handleKeyDown(keycode, scancode, mods, c->flag("autoRepeat"));
        }
    }
    // Enter, Tab and Backspace carry a control character: their keydown did it.
    if (type != "keyUp" && isTyped(text)) typeText(h, c, text);
    h.reply(c);
}

void dispatchTouch(Host& h, const CallPtr& c) {
    // Where each finger was last: a touchEnd says only which are left.
    static std::map<uint64_t, Point> fingers;
    engine::Engine& e = h.engine();
    const std::string type = c->str("type");
    if (type != "touchStart" && type != "touchMove" && type != "touchEnd" && type != "touchCancel")
        return h.fail(c, kInvalidParams, "Unexpected event type '" + type + "'");
    if (h.windowOf(c)) return h.fail(c, kServerError, "bro takes touches in the app's own window only");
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
        typeText(h, c, c->str("text"));
        h.reply(c);
    });
    h.on("Input.imeSetComposition", [](Host& h, const CallPtr& c) {
        const int from = static_cast<int>(c->num("selectionStart")), to = static_cast<int>(c->num("selectionEnd"));
        if (const uint64_t window = windowOf(h, c)) h.engine().hostTextEditing(window, c->str("text"), from, to - from);
        else h.engine().handleTextEditing(c->str("text"), from, to - from);
        h.reply(c);
    });
    h.on("Input.dispatchDragEvent", dispatchDrag);
    h.on("Input.setInterceptDrags", [](Host& h, const CallPtr& c) {
        h.sessionOf(c)->interceptDrags = c->flag("enabled");
        h.reply(c);
    });
}

}  // namespace bro::cdp
