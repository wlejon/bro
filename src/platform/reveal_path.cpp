#include "platform/reveal_path.h"

#include "util/process_spawn.h"

#include <filesystem>
#include <system_error>
#include <vector>

#if !defined(_WIN32) && !defined(__APPLE__)
#include <cstdlib>
#include <unistd.h>
#endif

namespace bro::platform {

namespace {

namespace fs = std::filesystem;

std::string utf8(const fs::path& p) {
    const std::u8string u = p.u8string();
    return std::string(u.begin(), u.end());
}

fs::path fromUtf8(const std::string& s) {
    return fs::path(std::u8string(s.begin(), s.end()));
}

#if !defined(_WIN32) && !defined(__APPLE__)
/// Whether `name` is an executable on PATH.
bool onPath(const char* name) {
    const char* path = std::getenv("PATH");
    if (!path) return false;
    std::string all(path);
    size_t from = 0;
    while (from <= all.size()) {
        size_t to = all.find(':', from);
        if (to == std::string::npos) to = all.size();
        const std::string dir = all.substr(from, to - from);
        if (!dir.empty() && access((dir + "/" + name).c_str(), X_OK) == 0) return true;
        from = to + 1;
    }
    return false;
}

/// A file URI for FileManager1: every byte outside the unreserved set and '/'
/// percent-encoded, so a name with spaces or non-ASCII letters arrives whole.
std::string fileUri(const std::string& path) {
    static const char* hex = "0123456789ABCDEF";
    std::string out = "file://";
    for (const unsigned char c : path) {
        const bool plain = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') ||
                           c == '/' || c == '-' || c == '_' || c == '.' || c == '~';
        if (plain) out += static_cast<char>(c);
        else { out += '%'; out += hex[c >> 4]; out += hex[c & 15]; }
    }
    return out;
}
#endif

}  // namespace

bool revealPath(const std::string& path, std::string& err) {
    std::error_code ec;
    const fs::path p = fromUtf8(path);
    if (path.empty() || !fs::exists(p, ec)) {
        err = "no such file: " + path;
        return false;
    }
    const std::string abs = utf8(fs::absolute(p, ec));
    std::vector<std::string> argv;
#if defined(__APPLE__)
    // -R selects it in a Finder window; for a folder it shows the folder.
    argv = {"/usr/bin/open", "-R", abs};
#elif defined(_WIN32)
    // explorer's switch and the path are one argument, as it parses them.
    argv = {"explorer.exe", "/select," + utf8(fromUtf8(abs).make_preferred())};
#else
    if (onPath("dbus-send")) {
        argv = {"dbus-send", "--session", "--dest=org.freedesktop.FileManager1", "--type=method_call",
                "/org/freedesktop/FileManager1", "org.freedesktop.FileManager1.ShowItems",
                "array:string:" + fileUri(abs), "string:"};
    } else {
        const bool dir = fs::is_directory(p, ec);
        argv = {"xdg-open", dir ? abs : utf8(fromUtf8(abs).parent_path())};
    }
#endif
    return util::spawnDetached(argv, "", err);
}

} // namespace bro::platform
