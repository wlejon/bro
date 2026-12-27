#pragma once

// Apps the OS starts when the person signs in: what bro.app.setOpenAtLogin
// rests on (bronze_host/host_app_login.cpp).
//
//   Windows  a value under HKCU\Software\Microsoft\Windows\CurrentVersion\Run,
//            the list Task Manager and Settings show and can switch off
//   Linux    ~/.config/autostart/<name>.desktop (XDG autostart)
//   macOS    a launchd user agent with RunAtLoad in ~/Library/LaunchAgents

#include <string>
#include <vector>

namespace bro::platform::login_item {

struct Item {
    std::string name;                  // unique, [A-Za-z0-9._-]
    std::string title;                 // what the person reads, where the OS shows one
    std::vector<std::string> command;  // argv[0] absolute
};

/// Create or replace it. False with `why`.
bool add(const Item& item, std::string& why);

/// Delete it; true when it is gone afterwards (absent counts).
bool remove(const std::string& name, std::string& why);

/// Whether the OS will start it: there, and not switched off by the person.
bool enabled(const std::string& name);

}  // namespace bro::platform::login_item
