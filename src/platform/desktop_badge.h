#pragma once
// The app's badge: a count, or a dot, on its taskbar button (Windows) or Dock
// icon (macOS). Main thread.

#include <cstdint>
#include <optional>

namespace bro::platform { class Window; }

namespace bro::platform::desktop {

struct Badge {
    bool shown = false;
    std::optional<uint64_t> count;  // none: a dot
    bool operator==(const Badge&) const = default;
};

/// Whether this desktop has a place for a badge.
bool hasBadges();

/// Show `badge` in place of the last one. False where it cannot be shown.
/// Headless keeps it for currentBadge alone.
bool setBadge(const Window* window, const Badge& badge);

/// The badge last set.
Badge currentBadge();

#ifdef __APPLE__
void showDockBadge(const Badge& badge);  // desktop_badge_mac.mm
#endif

}  // namespace bro::platform::desktop
