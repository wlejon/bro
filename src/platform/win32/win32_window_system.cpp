// The Win32 window system, and the services that belong to no window: power,
// the light / dark setting, opening a URL.
#include "platform/backends.h"
#include "platform/clipboard.h"
#include "platform/desktop_platform.h"
#include "platform/event_loop.h"
#include "platform/gamepads.h"
#include "platform/system_info.h"
#include "platform/win32/win32_window.h"
#include "util/log.h"

#include <objbase.h>
#include <shellapi.h>
#include <wtsapi32.h>

namespace bro::platform {

namespace win32 {

bool systemDark() {
    DWORD light = 1, size = sizeof light;
    RegGetValueW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",
                 L"AppsUseLightTheme", RRF_RT_REG_DWORD, nullptr, &light, &size);
    return light == 0;
}

namespace {

class Win32SystemInfo final : public SystemInfo {
public:
    PowerInfo power() override {
        PowerInfo info;
        SYSTEM_POWER_STATUS s{};
        if (!GetSystemPowerStatus(&s) || s.BatteryFlag == 255) return info;
        if (s.BatteryFlag & 128) {
            info.state = PowerInfo::State::NoBattery;
            return info;
        }
        const bool full = s.BatteryLifePercent != 255 && s.BatteryLifePercent >= 100;
        info.state = (s.BatteryFlag & 8) && !full ? PowerInfo::State::Charging
                     : s.ACLineStatus == 1        ? PowerInfo::State::Charged
                                                  : PowerInfo::State::OnBattery;
        if (s.BatteryLifePercent != 255) info.percent = s.BatteryLifePercent;
        if (s.BatteryLifeTime != static_cast<DWORD>(-1)) info.secondsLeft = static_cast<int>(s.BatteryLifeTime);
        return info;
    }

    SystemTheme theme() override { return systemDark() ? SystemTheme::Dark : SystemTheme::Light; }

    bool openUrl(const std::string& url, std::string* error) override {
        // Handlers may be shell extensions, which want a COM apartment.
        const HRESULT com = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
        const auto r = reinterpret_cast<INT_PTR>(
            ShellExecuteW(nullptr, L"open", desktop::utf8ToWide(url).c_str(), nullptr, nullptr, SW_SHOWNORMAL));
        if (SUCCEEDED(com)) CoUninitialize();
        if (r > 32) return true;
        if (error)
            *error = r == SE_ERR_NOASSOC || r == SE_ERR_ASSOCINCOMPLETE ? "nothing is set up to open it"
                     : r == ERROR_FILE_NOT_FOUND || r == ERROR_PATH_NOT_FOUND
                         ? "not found"
                         : "ShellExecute failed (" + std::to_string(r) + ")";
        return false;
    }

    std::optional<UserActivity> userActivity() override {
        LASTINPUTINFO last{};
        last.cbSize = sizeof last;
        if (!GetLastInputInfo(&last)) return std::nullopt;
        UserActivity now;
        now.idleMs = static_cast<double>(GetTickCount() - last.dwTime);  // both wrap at 32 bits
        LPWSTR data = nullptr;
        DWORD size = 0;
        if (WTSQuerySessionInformationW(WTS_CURRENT_SERVER_HANDLE, WTS_CURRENT_SESSION, WTSSessionInfoEx, &data, &size)) {
            const auto* info = reinterpret_cast<const WTSINFOEXW*>(data);
            now.locked = size >= sizeof *info && info->Level == 1 &&
                         info->Data.WTSInfoExLevel1.SessionFlags == WTS_SESSIONSTATE_LOCK;
            WTSFreeMemory(data);
        }
        return now;
    }
};

class Win32WindowSystem final : public WindowSystem {
public:
    const char* name() const override { return "win32"; }
    std::string driverName() const override {
        if (keepHidden()) return "offscreen";
        return allWindows().empty() ? "" : "windows";
    }
    std::unique_ptr<Window> createWindow(const WindowConfig& config) override {
        return std::make_unique<Win32Window>(config);
    }
    std::unique_ptr<EventLoop> createEventLoop() override { return win32::createEventLoop(); }
    void pumpEvents() override { pumpMessages(); }
    bool inputPending(bool continuous) override {
        using Kind = Event::Kind;
        for (const Event& e : eventQueue()) {
            if (e.kind == Kind::MouseDown || e.kind == Kind::MouseUp || e.kind == Kind::KeyDown ||
                e.kind == Kind::KeyUp || e.kind == Kind::FingerDown || e.kind == Kind::FingerUp)
                return true;
            if (continuous && (e.kind == Kind::MouseMove || e.kind == Kind::Wheel || e.kind == Kind::FingerMove))
                return true;
        }
        const UINT wanted = QS_KEY | QS_MOUSEBUTTON | (continuous ? QS_MOUSEMOVE : 0u);
        return (HIWORD(GetQueueStatus(wanted)) & wanted) != 0;
    }
    std::vector<std::string> vulkanInstanceExtensions() override {
        return {"VK_KHR_surface", "VK_KHR_win32_surface"};
    }
    Displays& displays() override { return win32::displays(); }
    Keyboard& keyboard() override { return win32::keyboard(); }
    Clipboard& clipboard() override { return win32::clipboard(); }
    DialogBackend& dialogs() override { return win32::dialogs(); }
    SystemInfo& systemInfo() override { return win32::systemInfo(); }
    Gamepads& gamepads() override { return win32::gamepads(); }
};

}  // namespace

SystemInfo& systemInfo() {
    static Win32SystemInfo s;
    return s;
}

}  // namespace win32

WindowSystem& nativeWindowSystem() {
    static win32::Win32WindowSystem s;
    return s;
}

}  // namespace bro::platform
