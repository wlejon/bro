#include "engine/input_assist.h"

#include "engine/settings.h"
#include "platform/keys.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <sstream>

namespace bro::engine {

namespace {

struct Key {
    const char* key;
    const char* fallback;
};

constexpr Key kKeys[] = {
    {"input.keyboard.repeat", "true"},
    {"input.keyboard.repeatDelayMs", "0"},
    {"input.keyboard.repeatRate", "0"},
    {"input.keyboard.slowKeysMs", "0"},
    {"input.keyboard.bounceKeysMs", "0"},
    {"input.keyboard.stickyKeys", "false"},
    {"input.mouse.swapButtons", "false"},
    {"input.mouse.sensitivity", "1"},
    {"input.mouse.invertY", "false"},
    {"input.scroll.invert", "false"},
    {"input.gamepad.deadzone", "0"},
    {"input.gamepad.curve", "1"},
    {"input.gamepad.invertLeftY", "false"},
    {"input.gamepad.invertRightY", "false"},
    {"input.gamepad.swapSticks", "false"},
    {"input.gamepad.swapConfirm", "false"},
    {"input.gamepad.vibration", "1"},
    {"input.gamepad.labels", "auto"},
    {"input.actions.toggle", ""},
};

// Without the system's numbers to go by, the engine's repeat starts after
// this and runs at this rate when only the other is set.
constexpr double kDefaultRepeatDelayMs = 500.0;
constexpr double kDefaultRepeatRateHz = 30.0;

float num(const Settings& s, const char* key, float fallback, float lo, float hi)
{
    const std::string t = s.getString(key);
    char* end = nullptr;
    const double d = t.empty() ? 0.0 : std::strtod(t.c_str(), &end);
    if (t.empty() || end == t.c_str() || !std::isfinite(d)) return fallback;
    return std::clamp(static_cast<float>(d), lo, hi);
}

bool flag(const Settings& s, const char* key) { return s.getString(key) == "true"; }

} // namespace

void defineInputAssistDefaults(Settings& settings)
{
    std::vector<std::pair<std::string, std::string>> defs;
    for (const auto& k : kKeys) defs.emplace_back(k.key, k.fallback);
    settings.defineEngineDefaults(defs);
}

InputAssistConfig readInputAssist(const Settings& s)
{
    InputAssistConfig c;
    c.repeat = s.getString("input.keyboard.repeat") != "false";
    c.repeatDelayMs = num(s, "input.keyboard.repeatDelayMs", 0, 0, 2000);
    c.repeatRateHz = num(s, "input.keyboard.repeatRate", 0, 0, 60);
    c.slowKeysMs = num(s, "input.keyboard.slowKeysMs", 0, 0, 2000);
    c.bounceKeysMs = num(s, "input.keyboard.bounceKeysMs", 0, 0, 2000);
    c.stickyKeys = flag(s, "input.keyboard.stickyKeys");
    c.swapButtons = flag(s, "input.mouse.swapButtons");
    c.sensitivity = num(s, "input.mouse.sensitivity", 1, 0.1f, 10);
    c.invertY = flag(s, "input.mouse.invertY");
    c.invertScroll = flag(s, "input.scroll.invert");
    c.stickDeadzone = num(s, "input.gamepad.deadzone", 0, 0, 0.5f);
    c.stickCurve = num(s, "input.gamepad.curve", 1, 0.25f, 4);
    c.invertLeftY = flag(s, "input.gamepad.invertLeftY");
    c.invertRightY = flag(s, "input.gamepad.invertRightY");
    c.swapSticks = flag(s, "input.gamepad.swapSticks");
    c.swapConfirm = flag(s, "input.gamepad.swapConfirm");
    c.vibration = num(s, "input.gamepad.vibration", 1, 0, 1);
    const std::string labels = s.getString("input.gamepad.labels");
    c.labels = labels == "xbox" || labels == "playstation" || labels == "nintendo" ? labels : "auto";
    std::stringstream list(s.getString("input.actions.toggle"));
    for (std::string name; std::getline(list, name, ',');) {
        name.erase(0, name.find_first_not_of(" \t"));
        name.erase(name.find_last_not_of(" \t") + 1);
        if (!name.empty()) c.toggleActions.insert(name);
    }
    return c;
}

void shapeStick(float& x, float& y, float deadzone, float curve)
{
    if (deadzone <= 0.0f && curve == 1.0f) return;
    const float r = std::hypot(x, y);
    if (r <= deadzone || r <= 0.0f) {
        x = y = 0.0f;
        return;
    }
    float t = std::min((r - deadzone) / (1.0f - deadzone), 1.0f);
    if (curve != 1.0f) t = std::pow(t, curve);
    x = x / r * t;
    y = y / r * t;
}

// ---------------------------------------------------------------------------
// Keyboard
// ---------------------------------------------------------------------------

int KeyboardAssist::groupOf(int sc) const
{
    namespace s = platform::sc;
    namespace m = platform::kmod;
    if (sc == s::LShift || sc == s::RShift) return m::LShift;
    if (sc == s::LCtrl || sc == s::RCtrl) return m::LCtrl;
    if (sc == s::LAlt || sc == s::RAlt) return m::LAlt;
    if (sc == s::LGui || sc == s::RGui) return m::LGui;
    return 0;
}

void KeyboardAssist::configure(const InputAssistConfig& cfg)
{
    const bool wasActive = cfg_.keyboardActive();
    const bool wasSticky = cfg_.stickyKeys;
    cfg_ = cfg;
    // Keys held back under the old settings are let go of, unseen: their
    // ups would reach the page without their downs.
    if (wasActive && !cfg_.keyboardActive()) reset();
    if (wasSticky && !cfg_.stickyKeys) sticky_.clear();
}

void KeyboardAssist::reset()
{
    for (auto it = held_.begin(); it != held_.end();) {
        if (it->second.delivered) ++it;
        else it = held_.erase(it);
    }
    bounced_.clear();
    sticky_.clear();
    modsDown_.clear();
    textMode_ = TextMode::Pass;
    repeatKey_ = 0;
}

int KeyboardAssist::latchedMods() const
{
    int m = 0;
    for (const auto& [bit, state] : sticky_)
        if (state > 0) m |= bit;
    return m;
}

int KeyboardAssist::lockedMods() const
{
    int m = 0;
    for (const auto& [bit, state] : sticky_)
        if (state == 2) m |= bit;
    return m;
}

void KeyboardAssist::consumeLatch()
{
    for (auto& [bit, state] : sticky_)
        if (state == 1) state = 0;
}

void KeyboardAssist::deliverDown(Held& h, double nowMs)
{
    const int latched = latchedMods();
    h.mod |= latched;
    h.delivered = true;
    h.downAt = h.lastRepeatAt = nowMs;
    sink_.down(h.keycode, h.scancode, h.mod, false);
    if (!groupOf(h.scancode)) {
        repeatKey_ = h.scancode;
        if (latched) consumeLatch();
    }
}

void KeyboardAssist::keyDown(int keycode, int sc, int mod, bool repeat, double nowMs)
{
    if (repeat) {
        auto it = held_.find(sc);
        const bool pass = cfg_.repeat && !cfg_.engineRepeat() && it != held_.end() &&
                          it->second.delivered && !bounced_.count(sc);
        textOwner_ = sc;
        textMode_ = pass ? TextMode::Pass : TextMode::Drop;
        if (pass) sink_.down(keycode, sc, it->second.mod, true);
        return;
    }
    textOwner_ = sc;
    if (cfg_.bounceKeysMs > 0) {
        auto r = lastRelease_.find(sc);
        if (r != lastRelease_.end() && nowMs - r->second < cfg_.bounceKeysMs) {
            bounced_.insert(sc);
            textMode_ = TextMode::Drop;
            return;
        }
    }
    const int group = groupOf(sc);
    if (group) {
        modsDown_.insert(sc);
        chordWhileMod_ = false;
    } else if (!modsDown_.empty()) {
        chordWhileMod_ = true;
    }
    Held h{keycode, sc, mod};
    h.downAt = nowMs;
    if (cfg_.slowKeysMs > 0) {
        held_[sc] = h;
        textMode_ = TextMode::Buffer;
        return;
    }
    const int latched = latchedMods();
    Held& slot = held_[sc] = h;
    deliverDown(slot, nowMs);
    if (group) textMode_ = TextMode::Pass;
    else if (latched & (platform::kmod::Ctrl | platform::kmod::Alt | platform::kmod::Gui)) textMode_ = TextMode::Drop;
    else if (latched & platform::kmod::Shift) textMode_ = TextMode::Shifted;
    else textMode_ = TextMode::Pass;
}

void KeyboardAssist::modifierUp(int sc)
{
    modsDown_.erase(sc);
    if (!cfg_.stickyKeys || chordWhileMod_) return;
    int& state = sticky_[groupOf(sc)];
    state = (state + 1) % 3;   // off -> latched -> locked -> off
}

void KeyboardAssist::keyUp(int keycode, int sc, int mod, double nowMs)
{
    if (bounced_.erase(sc)) return;
    auto it = held_.find(sc);
    if (textOwner_ == sc) textMode_ = TextMode::Pass;
    if (it != held_.end() && !it->second.delivered) {   // let go before slow keys took it
        held_.erase(it);
        if (groupOf(sc)) modsDown_.erase(sc);
        return;
    }
    lastRelease_[sc] = nowMs;
    const int downMod = it != held_.end() ? it->second.mod : mod;
    if (it != held_.end()) held_.erase(it);
    if (repeatKey_ == sc) repeatKey_ = 0;
    sink_.up(keycode, sc, groupOf(sc) ? mod : downMod, false);
    if (groupOf(sc)) modifierUp(sc);
}

void KeyboardAssist::text(const std::string& t)
{
    auto owner = held_.find(textOwner_);
    switch (textMode_) {
    case TextMode::Drop:
        return;
    case TextMode::Buffer:
        if (owner != held_.end()) owner->second.text += t;
        return;
    case TextMode::Shifted: {
        const std::string shifted = owner != held_.end() ? sink_.typed(textOwner_, platform::kmod::LShift) : "";
        const std::string& out = shifted.empty() ? t : shifted;
        if (owner != held_.end()) owner->second.text += out;
        sink_.text(out);
        return;
    }
    case TextMode::Pass:
        if (owner != held_.end() && owner->second.delivered && !owner->second.repeated) owner->second.text += t;
        sink_.text(t);
        return;
    }
}

void KeyboardAssist::tick(double nowMs)
{
    if (cfg_.slowKeysMs > 0) {
        for (auto& [sc, h] : held_) {
            if (h.delivered || nowMs - h.downAt < cfg_.slowKeysMs) continue;
            const int latched = latchedMods();
            deliverDown(h, nowMs);
            if (h.text.empty()) continue;
            if (latched & (platform::kmod::Ctrl | platform::kmod::Alt | platform::kmod::Gui)) {
                h.text.clear();
                continue;
            }
            if (latched & platform::kmod::Shift) {
                const std::string shifted = sink_.typed(sc, platform::kmod::LShift);
                if (!shifted.empty()) h.text = shifted;
            }
            sink_.text(h.text);
        }
    }
    if (!cfg_.engineRepeat() || !repeatKey_) return;
    auto it = held_.find(repeatKey_);
    if (it == held_.end() || !it->second.delivered) return;
    Held& h = it->second;
    const double delay = cfg_.repeatDelayMs > 0 ? cfg_.repeatDelayMs : kDefaultRepeatDelayMs;
    const double interval = 1000.0 / (cfg_.repeatRateHz > 0 ? cfg_.repeatRateHz : kDefaultRepeatRateHz);
    // A long frame catches up a few repeats, not every one it missed.
    for (int n = 0; n < 4; ++n) {
        const double due = h.repeated ? h.lastRepeatAt + interval : h.downAt + delay;
        if (nowMs < due) break;
        h.lastRepeatAt = due;
        h.repeated = true;
        sink_.down(h.keycode, h.scancode, h.mod, true);
        if (!h.text.empty()) sink_.text(h.text);
    }
}

} // namespace bro::engine
