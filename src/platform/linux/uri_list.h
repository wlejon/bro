#pragma once
// file:// URIs as paths: what a drop and the desktop portal hand over.

#include <string>
#include <vector>

namespace bro::platform {

inline std::string percentDecode(const std::string& s) {
    auto hex = [](char c) -> int {
        if (c >= '0' && c <= '9') return c - '0';
        if (c >= 'a' && c <= 'f') return c - 'a' + 10;
        if (c >= 'A' && c <= 'F') return c - 'A' + 10;
        return -1;
    };
    std::string out;
    for (size_t i = 0; i < s.size(); ++i) {
        if (s[i] == '%' && i + 2 < s.size()) {
            const int hi = hex(s[i + 1]), lo = hex(s[i + 2]);
            if (hi >= 0 && lo >= 0) {
                out.push_back(static_cast<char>(hi * 16 + lo));
                i += 2;
                continue;
            }
        }
        out.push_back(s[i]);
    }
    return out;
}

/// The local paths of a text/uri-list: one URI per line, '#' comments.
/// Anything that is not a file:// URI is left out.
inline std::vector<std::string> pathsFromUriList(const std::string& list) {
    std::vector<std::string> paths;
    size_t pos = 0;
    while (pos < list.size()) {
        size_t end = list.find('\n', pos);
        if (end == std::string::npos) end = list.size();
        std::string line = list.substr(pos, end - pos);
        pos = end + 1;
        while (!line.empty() && (line.back() == '\r' || line.back() == ' ')) line.pop_back();
        if (line.rfind("file://", 0) != 0) continue;
        std::string rest = line.substr(7);
        const size_t slash = rest.find('/');  // skip a host part
        if (slash != std::string::npos) rest = rest.substr(slash);
        paths.push_back(percentDecode(rest));
    }
    return paths;
}

}  // namespace bro::platform
