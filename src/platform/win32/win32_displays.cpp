// The attached displays on Windows. Positions and sizes are physical pixels
// of the desktop, as the process is per-monitor DPI aware.
#include "platform/desktop_platform.h"
#include "platform/win32/win32_backend.h"

#include <shellscalingapi.h>

#include <algorithm>
#include <map>
#include <set>
#include <tuple>

namespace bro::platform::win32 {

namespace {

// An id per device name (\\.\DISPLAY1), kept while the process runs.
uint32_t idOfDevice(const std::wstring& device) {
    static std::map<std::wstring, uint32_t> ids;
    return ids.try_emplace(device, static_cast<uint32_t>(ids.size() + 1)).first->second;
}

struct Attached {
    HMONITOR monitor;
    MONITORINFOEXW info;
};

std::vector<Attached> attached() {
    std::vector<Attached> out;
    EnumDisplayMonitors(nullptr, nullptr, [](HMONITOR m, HDC, LPRECT, LPARAM lp) -> BOOL {
        Attached a{m, {}};
        a.info.cbSize = sizeof a.info;
        if (GetMonitorInfoW(m, &a.info)) reinterpret_cast<std::vector<Attached>*>(lp)->push_back(a);
        return TRUE;
    }, reinterpret_cast<LPARAM>(&out));
    return out;
}

struct Panel {
    std::string name;       // the monitor's own ("DELL U2720Q")
    float refreshRate = 0;  // exact (59.94, not 59)
};

// By device name, from the display configuration.
std::map<std::wstring, Panel> panels() {
    std::map<std::wstring, Panel> out;
    UINT32 nPaths = 0, nModes = 0;
    if (GetDisplayConfigBufferSizes(QDC_ONLY_ACTIVE_PATHS, &nPaths, &nModes) != ERROR_SUCCESS) return out;
    std::vector<DISPLAYCONFIG_PATH_INFO> paths(nPaths);
    std::vector<DISPLAYCONFIG_MODE_INFO> modes(nModes);
    if (QueryDisplayConfig(QDC_ONLY_ACTIVE_PATHS, &nPaths, paths.data(), &nModes, modes.data(), nullptr) != ERROR_SUCCESS)
        return out;
    paths.resize(nPaths);
    for (const auto& p : paths) {
        DISPLAYCONFIG_SOURCE_DEVICE_NAME source{};
        source.header = {DISPLAYCONFIG_DEVICE_INFO_GET_SOURCE_NAME, sizeof source, p.sourceInfo.adapterId, p.sourceInfo.id};
        if (DisplayConfigGetDeviceInfo(&source.header) != ERROR_SUCCESS) continue;
        DISPLAYCONFIG_TARGET_DEVICE_NAME target{};
        target.header = {DISPLAYCONFIG_DEVICE_INFO_GET_TARGET_NAME, sizeof target, p.targetInfo.adapterId, p.targetInfo.id};
        Panel& panel = out[source.viewGdiDeviceName];
        if (DisplayConfigGetDeviceInfo(&target.header) == ERROR_SUCCESS)
            panel.name = desktop::wideToUtf8(target.monitorFriendlyDeviceName);
        const auto& r = p.targetInfo.refreshRate;
        if (r.Denominator) panel.refreshRate = static_cast<float>(r.Numerator) / static_cast<float>(r.Denominator);
    }
    return out;
}

class Win32Displays final : public Displays {
public:
    std::vector<DisplayInfo> list(const Window* window) override {
        setupProcess();
        std::vector<DisplayInfo> result;
        const uint32_t current = window ? window->currentDisplay() : 0;
        const auto known = panels();
        for (const Attached& a : attached()) {
            const RECT &full = a.info.rcMonitor, &work = a.info.rcWork;
            DisplayInfo d;
            d.id = idOfDevice(a.info.szDevice);
            d.x = full.left;
            d.y = full.top;
            d.width = full.right - full.left;
            d.height = full.bottom - full.top;
            d.workX = work.left;
            d.workY = work.top;
            d.workWidth = work.right - work.left;
            d.workHeight = work.bottom - work.top;
            d.contentScale = monitorScale(a.monitor);
            d.isPrimary = (a.info.dwFlags & MONITORINFOF_PRIMARY) != 0;
            d.isCurrent = d.id == current;
            if (auto it = known.find(a.info.szDevice); it != known.end()) {
                d.name = it->second.name;
                d.refreshRate = it->second.refreshRate;
            }
            if (d.name.empty()) d.name = desktop::wideToUtf8(a.info.szDevice);
            if (d.refreshRate <= 0.0f) {
                DEVMODEW mode{};
                mode.dmSize = sizeof mode;
                if (EnumDisplaySettingsW(a.info.szDevice, ENUM_CURRENT_SETTINGS, &mode))
                    d.refreshRate = static_cast<float>(mode.dmDisplayFrequency);
            }
            result.push_back(std::move(d));
        }
        return result;
    }

    std::vector<DisplayModeInfo> fullscreenModes(uint32_t displayId) override {
        std::vector<DisplayModeInfo> result;
        for (const Attached& a : attached()) {
            if (idOfDevice(a.info.szDevice) != displayId) continue;
            std::set<std::tuple<DWORD, DWORD, DWORD>, std::greater<>> modes;  // largest first
            DEVMODEW mode{};
            mode.dmSize = sizeof mode;
            for (DWORD i = 0; EnumDisplaySettingsW(a.info.szDevice, i, &mode); ++i)
                if (mode.dmBitsPerPel == 32) modes.insert({mode.dmPelsWidth, mode.dmPelsHeight, mode.dmDisplayFrequency});
            for (const auto& [w, h, hz] : modes)
                result.push_back({static_cast<int>(w), static_cast<int>(h), static_cast<float>(hz)});
        }
        return result;
    }
};

}  // namespace

uint32_t displayIdOf(HMONITOR monitor) {
    MONITORINFOEXW info{};
    info.cbSize = sizeof info;
    return monitor && GetMonitorInfoW(monitor, &info) ? idOfDevice(info.szDevice) : 0;
}

HMONITOR monitorOf(uint32_t displayId) {
    for (const Attached& a : attached())
        if (idOfDevice(a.info.szDevice) == displayId) return a.monitor;
    return nullptr;
}

float monitorScale(HMONITOR monitor) {
    UINT x = 96, y = 96;
    if (FAILED(GetDpiForMonitor(monitor, MDT_EFFECTIVE_DPI, &x, &y)) || !x) return 1.0f;
    return static_cast<float>(x) / 96.0f;
}

Displays& displays() {
    static Win32Displays d;
    return d;
}

}  // namespace bro::platform::win32
