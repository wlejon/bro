#pragma once

// What a pinned taskbar button of our windows starts (Windows), when it is not
// this executable: the launcher of an app that updates itself, whose versions
// each lie in a folder of their own (engine/update_layout.h). Set before the
// window is made; empty keeps the system's own answer.

#include <string>

namespace bro::platform {

struct RelaunchCommand {
    std::string executable;  // UTF-8, whole
    std::string name;        // shown on the button's menu
};

inline RelaunchCommand& relaunchCommand() {
    static RelaunchCommand c;
    return c;
}

}  // namespace bro::platform
