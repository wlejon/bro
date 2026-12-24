// Game controllers on Windows through XInput: the Xbox pads and the many
// that present themselves as one, up to four. XInput reports a state, not
// events, so it is read once a frame and compared.
#include "platform/event_loop.h"
#include "platform/gamepads.h"
#include "platform/win32/win32_backend.h"
#include "util/log.h"

#include <xinput.h>

#include <algorithm>
#include <array>
#include <cmath>

namespace bro::platform::win32 {

namespace {

constexpr WORD kGuide = 0x0400;  // only XInputGetStateEx reports it

struct Api {
    using GetState = DWORD(WINAPI*)(DWORD, XINPUT_STATE*);
    using SetState = DWORD(WINAPI*)(DWORD, XINPUT_VIBRATION*);
    GetState getState = nullptr;
    SetState setState = nullptr;

    Api() {
        HMODULE dll = LoadLibraryExW(L"xinput1_4.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
        if (!dll) {
            LOG_INFO("Gamepads: no xinput1_4.dll");
            return;
        }
        // Ordinal 100 is XInputGetState with the Guide button.
        getState = reinterpret_cast<GetState>(GetProcAddress(dll, MAKEINTRESOURCEA(100)));
        if (!getState) getState = reinterpret_cast<GetState>(GetProcAddress(dll, "XInputGetState"));
        setState = reinterpret_cast<SetState>(GetProcAddress(dll, "XInputSetState"));
    }
};

Api& api() {
    static Api a;
    return a;
}

struct Slot {
    uint32_t id = 0;  // the device's id while connected; 0: empty
    XINPUT_GAMEPAD state{};
    DWORD packet = 0;
    ULONGLONG rumbleUntil = 0;
};

std::array<Slot, XUSER_MAX_COUNT> g_slots;
bool g_started = false;
bool g_lookForNew = false;
uint32_t g_nextId = 1;

constexpr struct { WORD bit; GamepadButton button; } kButtons[] = {
    {XINPUT_GAMEPAD_A, GamepadButton::South},
    {XINPUT_GAMEPAD_B, GamepadButton::East},
    {XINPUT_GAMEPAD_X, GamepadButton::West},
    {XINPUT_GAMEPAD_Y, GamepadButton::North},
    {XINPUT_GAMEPAD_BACK, GamepadButton::Back},
    {kGuide, GamepadButton::Guide},
    {XINPUT_GAMEPAD_START, GamepadButton::Start},
    {XINPUT_GAMEPAD_LEFT_THUMB, GamepadButton::LeftStick},
    {XINPUT_GAMEPAD_RIGHT_THUMB, GamepadButton::RightStick},
    {XINPUT_GAMEPAD_LEFT_SHOULDER, GamepadButton::LeftShoulder},
    {XINPUT_GAMEPAD_RIGHT_SHOULDER, GamepadButton::RightShoulder},
    {XINPUT_GAMEPAD_DPAD_UP, GamepadButton::DpadUp},
    {XINPUT_GAMEPAD_DPAD_DOWN, GamepadButton::DpadDown},
    {XINPUT_GAMEPAD_DPAD_LEFT, GamepadButton::DpadLeft},
    {XINPUT_GAMEPAD_DPAD_RIGHT, GamepadButton::DpadRight},
};

float stick(SHORT v) { return std::max(-1.0f, static_cast<float>(v) / 32767.0f); }

void report(EventLoop& loop, Slot& slot, const XINPUT_GAMEPAD& now) {
    const XINPUT_GAMEPAD was = slot.state;
    slot.state = now;
    if (loop.onGamepadButton) {
        for (const auto& b : kButtons)
            if ((was.wButtons ^ now.wButtons) & b.bit)
                loop.onGamepadButton(slot.id, static_cast<int>(b.button), (now.wButtons & b.bit) != 0);
    }
    if (!loop.onGamepadAxis) return;
    auto axis = [&](GamepadAxis a, float before, float value) {
        if (before != value) loop.onGamepadAxis(slot.id, static_cast<int>(a), value);
    };
    // XInput's sticks are +y up; the web's are +y down.
    axis(GamepadAxis::LeftX, stick(was.sThumbLX), stick(now.sThumbLX));
    axis(GamepadAxis::LeftY, -stick(was.sThumbLY), -stick(now.sThumbLY));
    axis(GamepadAxis::RightX, stick(was.sThumbRX), stick(now.sThumbRX));
    axis(GamepadAxis::RightY, -stick(was.sThumbRY), -stick(now.sThumbRY));
    axis(GamepadAxis::LeftTrigger, was.bLeftTrigger / 255.0f, now.bLeftTrigger / 255.0f);
    axis(GamepadAxis::RightTrigger, was.bRightTrigger / 255.0f, now.bRightTrigger / 255.0f);
}

int slotOf(uint32_t id) {
    for (size_t i = 0; i < g_slots.size(); ++i)
        if (id && g_slots[i].id == id) return static_cast<int>(i);
    return -1;
}

class XInputGamepads final : public Gamepads {
public:
    void start() override {
        if (g_started || !api().getState) return;
        g_started = g_lookForNew = true;
    }
    bool open(uint32_t id, std::string* error) override {
        if (slotOf(id) >= 0) return true;
        if (error) *error = "the controller is gone";
        return false;
    }
    void close(uint32_t id) override { rumble(id, 0, 0, 0); }
    std::string name(uint32_t id) override { return slotOf(id) >= 0 ? "Xbox Controller" : ""; }
    bool rumble(uint32_t id, float strong, float weak, int durationMs) override {
        const int i = slotOf(id);
        if (i < 0 || !api().setState) return false;
        XINPUT_VIBRATION v{static_cast<WORD>(std::clamp(strong, 0.0f, 1.0f) * 65535.0f),
                           static_cast<WORD>(std::clamp(weak, 0.0f, 1.0f) * 65535.0f)};
        const bool on = v.wLeftMotorSpeed || v.wRightMotorSpeed;
        g_slots[static_cast<size_t>(i)].rumbleUntil = on ? GetTickCount64() + static_cast<ULONGLONG>(std::max(0, durationMs)) : 0;
        return api().setState(static_cast<DWORD>(i), &v) == ERROR_SUCCESS;
    }
    bool rumbleTriggers(uint32_t, float, float, int) override { return false; }  // not in XInput
};

}  // namespace

Gamepads& gamepads() {
    static XInputGamepads g;
    return g;
}

void gamepadDevicesChanged() { g_lookForNew = g_started; }

bool gamepadsNeedPolling() {
    return g_started && std::any_of(g_slots.begin(), g_slots.end(), [](const Slot& s) { return s.id != 0; });
}

bool gamepadMoved() {
    for (size_t i = 0; i < g_slots.size(); ++i) {
        if (!g_slots[i].id) continue;
        if (g_slots[i].rumbleUntil && GetTickCount64() >= g_slots[i].rumbleUntil) return true;
        XINPUT_STATE s{};
        if (api().getState(static_cast<DWORD>(i), &s) != ERROR_SUCCESS || s.dwPacketNumber != g_slots[i].packet) return true;
    }
    return false;
}

void pollGamepads(EventLoop& loop) {
    if (!g_started) return;
    // Asking about an empty slot is slow: only when a device came or went.
    const bool look = g_lookForNew;
    g_lookForNew = false;
    for (size_t i = 0; i < g_slots.size(); ++i) {
        Slot& slot = g_slots[i];
        if (!slot.id && !look) continue;
        XINPUT_STATE s{};
        if (api().getState(static_cast<DWORD>(i), &s) != ERROR_SUCCESS) {
            if (!slot.id) continue;
            const uint32_t id = slot.id;
            slot = Slot{};
            if (loop.onGamepadRemoved) loop.onGamepadRemoved(id);
            continue;
        }
        if (!slot.id) {
            slot.id = g_nextId++;
            if (loop.onGamepadAdded) loop.onGamepadAdded(slot.id);
        }
        if (slot.rumbleUntil && GetTickCount64() >= slot.rumbleUntil) gamepads().rumble(slot.id, 0, 0, 0);
        slot.packet = s.dwPacketNumber;
        report(loop, slot, s.Gamepad);
    }
}

}  // namespace bro::platform::win32
