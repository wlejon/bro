#include "platform/login_item.h"

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <sstream>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace bro::platform::login_item {

#ifdef _WIN32

namespace {

constexpr wchar_t kRun[] = L"Software\\Microsoft\\Windows\\CurrentVersion\\Run";
// Where Task Manager and Settings keep that the person switched one off: the
// first byte of the value is odd then.
constexpr wchar_t kApproved[] =
    L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\StartupApproved\\Run";

std::wstring wide(const std::string& s) {
    const int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
    std::wstring out(static_cast<size_t>(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), out.data(), n);
    return out;
}

// One argument as CommandLineToArgvW reads it back.
std::string quoted(const std::string& arg) {
    std::string out = "\"";
    size_t slashes = 0;
    for (const char c : arg) {
        if (c == '\\') {
            ++slashes;
            continue;
        }
        out.append(c == '"' ? slashes * 2 + 1 : slashes, '\\');
        slashes = 0;
        out += c;
    }
    out.append(slashes * 2, '\\');
    return out + '"';
}

}  // namespace

bool add(const Item& item, std::string& why) {
    std::string line;
    for (const std::string& a : item.command) line += (line.empty() ? "" : " ") + quoted(a);
    const std::wstring name = wide(item.name), value = wide(line);
    // (The OS runs no longer line from here.)
    if (value.size() > 260) {
        why = "the command is longer than the 260 characters Windows starts from its list";
        return false;
    }
    const LSTATUS s = RegSetKeyValueW(HKEY_CURRENT_USER, kRun, name.c_str(), REG_SZ, value.c_str(),
                                      static_cast<DWORD>((value.size() + 1) * sizeof(wchar_t)));
    if (s != ERROR_SUCCESS) {
        why = "writing the list of what starts at sign-in failed (" + std::to_string(s) + ")";
        return false;
    }
    RegDeleteKeyValueW(HKEY_CURRENT_USER, kApproved, name.c_str());
    return true;
}

bool remove(const std::string& name, std::string& why) {
    const std::wstring w = wide(name);
    RegDeleteKeyValueW(HKEY_CURRENT_USER, kApproved, w.c_str());
    const LSTATUS s = RegDeleteKeyValueW(HKEY_CURRENT_USER, kRun, w.c_str());
    if (s == ERROR_SUCCESS || s == ERROR_FILE_NOT_FOUND) return true;
    why = "changing the list of what starts at sign-in failed (" + std::to_string(s) + ")";
    return false;
}

bool enabled(const std::string& name) {
    const std::wstring w = wide(name);
    if (RegGetValueW(HKEY_CURRENT_USER, kRun, w.c_str(), RRF_RT_REG_SZ, nullptr, nullptr, nullptr) != ERROR_SUCCESS)
        return false;
    BYTE state[64] = {};
    DWORD size = sizeof state;
    const LSTATUS s =
        RegGetValueW(HKEY_CURRENT_USER, kApproved, w.c_str(), RRF_RT_REG_BINARY, nullptr, state, &size);
    return s != ERROR_SUCCESS || size == 0 || (state[0] & 1) == 0;
}

#else

namespace {

namespace fs = std::filesystem;

fs::path fileOf(const std::string& name) {
    const char* home = std::getenv("HOME");
#ifdef __APPLE__
    return fs::path(home ? home : "/") / "Library/LaunchAgents" / (name + ".login.plist");
#else
    const char* config = std::getenv("XDG_CONFIG_HOME");
    const fs::path base = config && *config ? fs::path(config) : fs::path(home ? home : "/") / ".config";
    return base / "autostart" / (name + ".desktop");
#endif
}

std::string contentOf(const Item& item) {
    std::string out;
#ifdef __APPLE__
    const auto text = [](const std::string& s) {
        std::string e;
        for (const char c : s) {
            if (c == '&') e += "&amp;";
            else if (c == '<') e += "&lt;";
            else if (c == '>') e += "&gt;";
            else e += c;
        }
        return "<string>" + e + "</string>";
    };
    out = "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
          "<!DOCTYPE plist PUBLIC \"-//Apple//DTD PLIST 1.0//EN\" \"http://www.apple.com/DTDs/PropertyList-1.0.dtd\">\n"
          "<plist version=\"1.0\"><dict>\n<key>Label</key>" + text(item.name + ".login") +
          "\n<key>RunAtLoad</key><true/>\n<key>ProcessType</key><string>Interactive</string>\n"
          "<key>ProgramArguments</key><array>\n";
    for (const std::string& a : item.command) out += text(a) + "\n";
    out += "</array>\n</dict></plist>\n";
#else
    // Quoted as the Desktop Entry spec has it: the string's own escaping on
    // top of the quoted argument's, and a percent sign doubled.
    std::string exec;
    for (const std::string& a : item.command) {
        exec += exec.empty() ? "\"" : " \"";
        for (const char c : a) {
            if (c == '\\') exec += "\\\\\\\\";
            else if (c == '"' || c == '`' || c == '$') exec += std::string("\\\\") + c;
            else if (c == '%') exec += "%%";
            else exec += c;
        }
        exec += '"';
    }
    out = "[Desktop Entry]\nType=Application\nName=" + item.title + "\nExec=" + exec + "\nTerminal=false\n";
#endif
    return out;
}

}  // namespace

bool add(const Item& item, std::string& why) {
    const fs::path file = fileOf(item.name);
    std::error_code ec;
    fs::create_directories(file.parent_path(), ec);
    std::ofstream out(file, std::ios::binary | std::ios::trunc);
    out << contentOf(item);
    out.close();
    if (out) return true;
    why = "writing " + file.string() + " failed";
    return false;
}

bool remove(const std::string& name, std::string& why) {
    std::error_code ec;
    fs::remove(fileOf(name), ec);
    if (!ec) return true;
    why = "removing " + fileOf(name).string() + " failed: " + ec.message();
    return false;
}

bool enabled(const std::string& name) {
    std::ifstream in(fileOf(name), std::ios::binary);
    if (!in) return false;
#ifndef __APPLE__
    // How desktops switch one off.
    for (std::string line; std::getline(in, line);)
        if (line == "Hidden=true" || line == "X-GNOME-Autostart-enabled=false") return false;
#endif
    return true;
}

#endif

}  // namespace bro::platform::login_item
