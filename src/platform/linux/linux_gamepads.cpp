// Game controllers on Linux through evdev. Every pad the kernel drives
// reports the kernel's gamepad codes (Documentation/input/gamepad.rst), and
// one mapping reads them all; there is no table of devices.
//
// The face buttons are read by their Xbox labels: BTN_X is the left one and
// BTN_Y the top one, as xpad and the generic HID driver report them. A driver
// that names them by position instead (Sony's, Nintendo's: BTN_X is
// BTN_NORTH) has those two the other way round.
#include "platform/event_loop.h"
#include "platform/linux/linux_services.h"
#include "util/log.h"

#include <fcntl.h>
#include <linux/input.h>
#include <sys/inotify.h>
#include <sys/ioctl.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <cerrno>
#include <cstring>
#include <dirent.h>
#include <fstream>
#include <memory>
#include <utility>
#include <vector>

namespace bro::platform {

namespace {

constexpr int kButtonCount = static_cast<int>(GamepadButton::DpadRight) + 1;
constexpr int kAxisCount = static_cast<int>(GamepadAxis::RightTrigger) + 1;

constexpr struct { uint16_t code; GamepadButton button; } kButtons[] = {
    {BTN_A, GamepadButton::South},          {BTN_B, GamepadButton::East},
    {BTN_X, GamepadButton::West},           {BTN_Y, GamepadButton::North},
    {BTN_SELECT, GamepadButton::Back},      {BTN_MODE, GamepadButton::Guide},
    {BTN_START, GamepadButton::Start},      {BTN_THUMBL, GamepadButton::LeftStick},
    {BTN_THUMBR, GamepadButton::RightStick}, {BTN_TL, GamepadButton::LeftShoulder},
    {BTN_TR, GamepadButton::RightShoulder}, {BTN_DPAD_UP, GamepadButton::DpadUp},
    {BTN_DPAD_DOWN, GamepadButton::DpadDown}, {BTN_DPAD_LEFT, GamepadButton::DpadLeft},
    {BTN_DPAD_RIGHT, GamepadButton::DpadRight},
};

struct State {
    std::array<bool, kButtonCount> buttons{};
    std::array<float, kAxisCount> axes{};
};

constexpr size_t kLongBits = sizeof(unsigned long) * 8;
template <size_t Bits>
using BitArray = std::array<unsigned long, (Bits + kLongBits - 1) / kLongBits>;
template <size_t N>
bool bitSet(const std::array<unsigned long, N>& a, unsigned bit) {
    return (a[bit / kLongBits] >> (bit % kLongBits)) & 1ul;
}

struct Pad {
    uint32_t id = 0;
    std::string node;  // "event7"
    std::string name;
    int fd = -1;
    bool announced = false;
    bool resync = false;  // the kernel dropped events: read the state again
    State state;
    std::array<input_absinfo, ABS_CNT> abs{};
    BitArray<ABS_CNT> hasAbs{};
    // Which axes are the right stick and the triggers: RX/RY and Z/RZ on
    // most; a pad with no RX has its right stick on Z/RZ and its triggers on
    // brake and gas, or as buttons alone.
    int rightX = ABS_RX, rightY = ABS_RY, leftTrigger = ABS_Z, rightTrigger = ABS_RZ;
    int effect = -1;  // the uploaded rumble effect
    bool rumbles = false;

    ~Pad() { if (fd >= 0) ::close(fd); }
};

std::vector<std::unique_ptr<Pad>> g_pads;
bool g_started = false;
bool g_scan = false;
int g_inotify = -1;
uint32_t g_nextId = 1;

Pad* padOf(uint32_t id) {
    for (auto& p : g_pads)
        if (id && p->id == id) return p.get();
    return nullptr;
}

// Whether `node` has a gamepad's south button, asked of sysfs: opening every
// input device to ask it costs milliseconds each to close again.
bool isGamepad(const std::string& node) {
    std::ifstream in("/sys/class/input/" + node + "/device/capabilities/key");
    // Hex words, the highest first.
    std::vector<unsigned long> words;
    for (std::string w; in >> w;) words.push_back(std::strtoul(w.c_str(), nullptr, 16));
    const size_t word = BTN_GAMEPAD / kLongBits;
    return word < words.size() && ((words[words.size() - 1 - word] >> (BTN_GAMEPAD % kLongBits)) & 1ul);
}

float stick(const input_absinfo& a, int v) {
    if (a.minimum < 0 && a.maximum > 0)  // rests at 0
        return std::clamp(v >= 0 ? static_cast<float>(v) / a.maximum : -static_cast<float>(v) / a.minimum, -1.0f, 1.0f);
    if (a.maximum <= a.minimum) return 0.0f;
    return std::clamp(2.0f * static_cast<float>(v - a.minimum) / static_cast<float>(a.maximum - a.minimum) - 1.0f, -1.0f, 1.0f);
}

float trigger(const input_absinfo& a, int v) {
    if (a.maximum <= a.minimum) return 0.0f;
    return std::clamp(static_cast<float>(v - a.minimum) / static_cast<float>(a.maximum - a.minimum), 0.0f, 1.0f);
}

void setAxis(Pad& p, State& s, int code, int v) {
    auto put = [&](GamepadAxis a, float value) { s.axes[static_cast<size_t>(a)] = value; };
    auto press = [&](GamepadButton b, bool on) { s.buttons[static_cast<size_t>(b)] = on; };
    if (code < 0 || code >= ABS_CNT || !bitSet(p.hasAbs, static_cast<unsigned>(code))) return;
    const input_absinfo& a = p.abs[static_cast<size_t>(code)];
    if (code == ABS_X) put(GamepadAxis::LeftX, stick(a, v));
    else if (code == ABS_Y) put(GamepadAxis::LeftY, stick(a, v));  // +y down, as the web's
    else if (code == p.rightX) put(GamepadAxis::RightX, stick(a, v));
    else if (code == p.rightY) put(GamepadAxis::RightY, stick(a, v));
    else if (code == p.leftTrigger) put(GamepadAxis::LeftTrigger, trigger(a, v));
    else if (code == p.rightTrigger) put(GamepadAxis::RightTrigger, trigger(a, v));
    else if (code == ABS_HAT0X) {
        press(GamepadButton::DpadLeft, v < 0);
        press(GamepadButton::DpadRight, v > 0);
    } else if (code == ABS_HAT0Y) {
        press(GamepadButton::DpadUp, v < 0);
        press(GamepadButton::DpadDown, v > 0);
    }
}

void setKey(Pad& p, State& s, int code, bool down) {
    for (const auto& b : kButtons)
        if (b.code == code) s.buttons[static_cast<size_t>(b.button)] = down;
    // The trigger buttons are the triggers of a pad with no trigger axes.
    if (code == BTN_TL2 && !bitSet(p.hasAbs, static_cast<unsigned>(p.leftTrigger)))
        s.axes[static_cast<size_t>(GamepadAxis::LeftTrigger)] = down ? 1.0f : 0.0f;
    if (code == BTN_TR2 && !bitSet(p.hasAbs, static_cast<unsigned>(p.rightTrigger)))
        s.axes[static_cast<size_t>(GamepadAxis::RightTrigger)] = down ? 1.0f : 0.0f;
}

State readState(Pad& p) {
    State s;
    BitArray<KEY_CNT> keys{};
    if (::ioctl(p.fd, EVIOCGKEY(sizeof keys), keys.data()) >= 0) {
        for (const auto& b : kButtons)
            if (bitSet(keys, b.code)) setKey(p, s, b.code, true);
        for (int c : {BTN_TL2, BTN_TR2})
            if (bitSet(keys, static_cast<unsigned>(c))) setKey(p, s, c, true);
    }
    for (int c = 0; c < ABS_CNT; ++c) {
        if (!bitSet(p.hasAbs, static_cast<unsigned>(c)) || c >= ABS_MT_SLOT) continue;
        input_absinfo a{};
        if (::ioctl(p.fd, EVIOCGABS(c), &a) >= 0) setAxis(p, s, c, a.value);
    }
    return s;
}

void openNew(const std::string& node) {
    if (!isGamepad(node)) return;
    const std::string path = "/dev/input/" + node;
    int fd = ::open(path.c_str(), O_RDWR | O_NONBLOCK | O_CLOEXEC);  // writing is for the rumble
    const bool writable = fd >= 0;
    if (fd < 0) fd = ::open(path.c_str(), O_RDONLY | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0) {
        // udev grants the seat's user access a moment after the node appears;
        // that is a change of attributes, and looks again.
        LOG_INFO("Gamepads: cannot open %s (%s)", path.c_str(), std::strerror(errno));
        return;
    }
    auto p = std::make_unique<Pad>();
    p->fd = fd;
    p->node = node;
    char name[256] = {};
    if (::ioctl(fd, EVIOCGNAME(sizeof name - 1), name) >= 0) p->name = name;
    ::ioctl(fd, EVIOCGBIT(EV_ABS, sizeof p->hasAbs), p->hasAbs.data());
    for (int c = 0; c < ABS_MT_SLOT; ++c)
        if (bitSet(p->hasAbs, static_cast<unsigned>(c))) ::ioctl(fd, EVIOCGABS(c), &p->abs[static_cast<size_t>(c)]);
    if (!bitSet(p->hasAbs, ABS_RX)) {
        p->rightX = ABS_Z;
        p->rightY = ABS_RZ;
        p->leftTrigger = ABS_BRAKE;
        p->rightTrigger = ABS_GAS;
    }
    BitArray<FF_CNT> ff{};
    p->rumbles = writable && ::ioctl(fd, EVIOCGBIT(EV_FF, sizeof ff), ff.data()) >= 0 && bitSet(ff, FF_RUMBLE);
    p->id = g_nextId++;
    LOG_INFO("Gamepads: %s (%s)", p->name.c_str(), path.c_str());
    g_pads.push_back(std::move(p));
}

void scan() {
    DIR* dir = ::opendir("/dev/input");
    if (!dir) return;
    while (const dirent* e = ::readdir(dir)) {
        const std::string node = e->d_name;
        if (node.rfind("event", 0) != 0) continue;
        if (std::any_of(g_pads.begin(), g_pads.end(), [&](const auto& p) { return p->node == node; })) continue;
        openNew(node);
    }
    ::closedir(dir);
}

void report(EventLoop& loop, Pad& p, const State& now) {
    const State was = std::exchange(p.state, now);
    const uint32_t id = p.id;
    for (int b = 0; b < kButtonCount; ++b)
        if (was.buttons[static_cast<size_t>(b)] != now.buttons[static_cast<size_t>(b)] && loop.onGamepadButton)
            loop.onGamepadButton(id, b, now.buttons[static_cast<size_t>(b)]);
    for (int a = 0; a < kAxisCount; ++a)
        if (was.axes[static_cast<size_t>(a)] != now.axes[static_cast<size_t>(a)] && loop.onGamepadAxis)
            loop.onGamepadAxis(id, a, now.axes[static_cast<size_t>(a)]);
}

// False when the pad is gone.
bool readPad(EventLoop& loop, Pad& p) {
    State now = p.state;
    input_event events[64];
    for (;;) {
        const ssize_t n = ::read(p.fd, events, sizeof events);
        if (n < 0 && errno == EINTR) continue;
        if (n < 0 && errno == EAGAIN) break;
        if (n <= 0) return false;
        for (size_t i = 0; i < static_cast<size_t>(n) / sizeof events[0]; ++i) {
            const input_event& e = events[i];
            if (e.type == EV_SYN && e.code == SYN_DROPPED) p.resync = true;
            else if (e.type == EV_KEY) setKey(p, now, e.code, e.value != 0);
            else if (e.type == EV_ABS) setAxis(p, now, e.code, e.value);
            // Each report is told on its own: a press and release within one
            // frame are both seen.
            else if (e.type == EV_SYN && e.code == SYN_REPORT && !p.resync) report(loop, p, now);
        }
    }
    if (std::exchange(p.resync, false)) report(loop, p, readState(p));
    return true;
}

class EvdevGamepads final : public Gamepads {
public:
    void start() override {
        if (g_started) return;
        g_started = g_scan = true;
        g_inotify = ::inotify_init1(IN_NONBLOCK | IN_CLOEXEC);
        if (g_inotify >= 0 && ::inotify_add_watch(g_inotify, "/dev/input", IN_CREATE | IN_MOVED_TO | IN_ATTRIB) < 0)
            LOG_INFO("Gamepads: cannot watch /dev/input (%s); a pad plugged in later is not seen", std::strerror(errno));
    }
    bool open(uint32_t id, std::string* error) override {
        if (padOf(id)) return true;
        if (error) *error = "the controller is gone";
        return false;
    }
    void close(uint32_t id) override { rumble(id, 0, 0, 0); }
    std::string name(uint32_t id) override {
        const Pad* p = padOf(id);
        return p ? p->name : std::string();
    }
    bool rumble(uint32_t id, float strong, float weak, int durationMs) override {
        Pad* p = padOf(id);
        if (!p || !p->rumbles) return false;
        ff_effect e{};
        e.type = FF_RUMBLE;
        e.id = static_cast<int16_t>(p->effect);  // -1: a new one; else the same, changed
        e.u.rumble.strong_magnitude = static_cast<uint16_t>(std::clamp(strong, 0.0f, 1.0f) * 65535.0f);
        e.u.rumble.weak_magnitude = static_cast<uint16_t>(std::clamp(weak, 0.0f, 1.0f) * 65535.0f);
        e.replay.length = static_cast<uint16_t>(std::clamp(durationMs, 0, 0x7fff));
        const bool on = e.replay.length && (e.u.rumble.strong_magnitude || e.u.rumble.weak_magnitude);
        if (!on && p->effect < 0) return true;  // never started
        if (on) {
            if (::ioctl(p->fd, EVIOCSFF, &e) < 0) return false;
            p->effect = e.id;
        }
        input_event play{};
        play.type = EV_FF;
        play.code = static_cast<uint16_t>(p->effect);
        play.value = on ? 1 : 0;
        return ::write(p->fd, &play, sizeof play) == static_cast<ssize_t>(sizeof play);
    }
    bool rumbleTriggers(uint32_t, float, float, int) override { return false; }  // evdev has none
};

}  // namespace

Gamepads& linuxGamepads() {
    static EvdevGamepads g;
    return g;
}

void pollLinuxGamepads(EventLoop& loop) {
    if (!g_started) return;
    if (g_inotify >= 0) {
        alignas(inotify_event) char buf[4096];
        while (::read(g_inotify, buf, sizeof buf) > 0) g_scan = true;
    }
    if (std::exchange(g_scan, false)) scan();
    for (size_t i = 0; i < g_pads.size();) {
        Pad& p = *g_pads[i];
        if (!std::exchange(p.announced, true)) {
            if (loop.onGamepadAdded) loop.onGamepadAdded(p.id);
            report(loop, p, readState(p));  // what is held already
        }
        if (readPad(loop, p)) {
            ++i;
            continue;
        }
        const uint32_t id = p.id;
        g_pads.erase(g_pads.begin() + static_cast<std::ptrdiff_t>(i));
        if (loop.onGamepadRemoved) loop.onGamepadRemoved(id);
    }
}

}  // namespace bro::platform
