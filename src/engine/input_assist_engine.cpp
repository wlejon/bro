// The engine's side of the viewer's input settings (input_assist.h): the
// keyboard assist's sink back into the key and text handlers, the settings
// read on a change, and the per-frame tick that lets slow keys through and
// repeats keys.

#include "engine/engine.h"
#include "engine/engine_impl.h"
#include "engine/game_input.h"
#include "engine/input_assist.h"
#include "platform/keyboard.h"
#include "platform/keys.h"

namespace bro::engine {

namespace {

std::string utf8(uint32_t cp)
{
    std::string s;
    if (cp < 0x80) {
        s += static_cast<char>(cp);
    } else if (cp < 0x800) {
        s += static_cast<char>(0xC0 | (cp >> 6));
        s += static_cast<char>(0x80 | (cp & 0x3F));
    } else if (cp < 0x10000) {
        s += static_cast<char>(0xE0 | (cp >> 12));
        s += static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
        s += static_cast<char>(0x80 | (cp & 0x3F));
    } else if (cp < 0x110000) {
        s += static_cast<char>(0xF0 | (cp >> 18));
        s += static_cast<char>(0x80 | ((cp >> 12) & 0x3F));
        s += static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
        s += static_cast<char>(0x80 | (cp & 0x3F));
    }
    return s;
}

} // namespace

void Engine::Impl::initInputAssist()
{
    KeyboardAssist::Sink sink;
    auto deliver = [this](auto&& fn) {
        const bool was = assistDelivering_;
        assistDelivering_ = true;
        fn();
        assistDelivering_ = was;
    };
    sink.down = [this, deliver](int k, int s, int m, bool r) { deliver([&] { engine_.handleKeyDown(k, s, m, r); }); };
    sink.up = [this, deliver](int k, int s, int m, bool r) { deliver([&] { engine_.handleKeyUp(k, s, m, r); }); };
    sink.text = [this, deliver](const std::string& t) { deliver([&] { engine_.handleTextInput(t); }); };
    sink.typed = [](int scancode, int mod) -> std::string {
        const auto key = platform::keyboard().layoutKeycode(static_cast<platform::Scancode>(scancode),
                                                            static_cast<platform::KeyMods>(mod));
        const uint32_t cp = static_cast<uint32_t>(key);
        // Keys that type nothing carry the scancode mask (1 << 30).
        if (cp < 0x20 || cp == 0x7F || (cp & (1u << 30))) return {};
        return utf8(cp);
    };
    keyAssist_ = std::make_unique<KeyboardAssist>(std::move(sink));
    defineInputAssistDefaults(*settings_);
    applyInputAssist();
}

void Engine::Impl::applyInputAssist()
{
    if (!settings_ || !keyAssist_) return;
    inputAssist_ = readInputAssist(*settings_);
    keyAssist_->configure(inputAssist_);
    gameInput_->inputAssistChanged();
}

void Engine::Impl::tickInputAssist()
{
    if (keyAssist_ && inputAssist_.keyboardActive()) keyAssist_->tick(clock_.now());
}

std::pair<int, int> Engine::stickyModifiers() const
{
    if (!impl_->keyAssist_) return {0, 0};
    return {impl_->keyAssist_->latchedMods(), impl_->keyAssist_->lockedMods()};
}

} // namespace bro::engine
