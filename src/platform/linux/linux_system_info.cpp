#include "platform/linux/linux_services.h"
#include "util/process_spawn.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <system_error>

namespace bro::platform {

namespace {

namespace fs = std::filesystem;

std::string readLine(const fs::path& file) {
    std::ifstream in(file);
    std::string line;
    std::getline(in, line);
    return line;
}

// -1 when the attribute is absent or no number.
double readNumber(const fs::path& file) {
    const std::string s = readLine(file);
    char* end = nullptr;
    const double v = std::strtod(s.c_str(), &end);
    return end == s.c_str() ? -1.0 : v;
}

class LinuxSystemInfo final : public SystemInfo {
public:
    PowerInfo power() override { return readPowerSupplies("/sys/class/power_supply"); }

    SystemTheme theme() override {
        switch (portalColorScheme()) {
            case 1: return SystemTheme::Dark;
            case 2: return SystemTheme::Light;
            default: return SystemTheme::Unknown;
        }
    }

    bool openUrl(const std::string& url, std::string* error) override {
        std::string err;
        const std::string opener = util::findOnPath("xdg-open");
        if (opener.empty()) err = "xdg-open was not found on PATH";
        else if (url.empty() || url[0] == '-') err = "not a URL: " + url;
        else if (util::spawnDetached({opener, url}, "", err)) return true;
        if (error) *error = err;
        return false;
    }
};

}  // namespace

// Several batteries (a laptop with two) read as one: their charge weighed by
// capacity, running down when any of them is.
PowerInfo readPowerSupplies(const std::string& root) {
    PowerInfo info;
    std::error_code ec;
    if (!fs::is_directory(root, ec)) return info;

    bool any = false, discharging = false, charging = false;
    double percentSum = 0.0, weightSum = 0.0, now = 0.0, rate = 0.0, seconds = -1.0;
    for (const auto& entry : fs::directory_iterator(root, ec)) {
        const fs::path& dir = entry.path();
        if (readLine(dir / "type") != "Battery") continue;
        if (readLine(dir / "scope") == "Device") continue;  // a mouse's, a headset's
        if (readLine(dir / "present") == "0") continue;
        any = true;
        const std::string status = readLine(dir / "status");
        discharging |= status == "Discharging";
        charging |= status == "Charging";

        // Energy in uWh and power in uW, or charge in uAh and current in uA.
        const bool energy = readNumber(dir / "energy_now") >= 0.0;
        const double left = readNumber(dir / (energy ? "energy_now" : "charge_now"));
        const double full = readNumber(dir / (energy ? "energy_full" : "charge_full"));
        // Some drivers report a current out of the battery as negative.
        const double draw = std::abs(readNumber(dir / (energy ? "power_now" : "current_now")));
        double percent = readNumber(dir / "capacity");
        if (percent < 0.0 && left >= 0.0 && full > 0.0) percent = left / full * 100.0;
        if (percent >= 0.0) {
            const double weight = full > 0.0 ? full : 1.0;
            percentSum += percent * weight;
            weightSum += weight;
        }
        if (status == "Discharging") {
            if (left > 0.0 && draw > 1.0) {  // 1: absent (-1), or a driver's idle reading
                now += left;
                rate += draw;
            }
            seconds = std::max(seconds, readNumber(dir / "time_to_empty_now"));
        }
    }
    if (ec) return info;
    if (!any) {
        info.state = PowerInfo::State::NoBattery;
        return info;
    }
    // "Full" and "Not charging" (held below full on mains) are both charged.
    info.state = discharging ? PowerInfo::State::OnBattery
                 : charging  ? PowerInfo::State::Charging
                             : PowerInfo::State::Charged;
    if (weightSum > 0.0) info.percent = std::clamp(static_cast<int>(std::lround(percentSum / weightSum)), 0, 100);
    if (discharging) {
        if (rate > 0.0) seconds = now / rate * 3600.0;
        if (seconds > 0.0) info.secondsLeft = static_cast<int>(std::min(seconds, 1.0e9));
    }
    return info;
}

SystemInfo& linuxSystemInfo() {
    static LinuxSystemInfo s;
    return s;
}

}  // namespace bro::platform
