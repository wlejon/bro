// Paths, URLs and the text of files (cdp_text.h).

#include "cdp/cdp_text.h"

#include "cdp/cdp_host.h"

#include <algorithm>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <regex>

namespace bro::cdp {

std::string slashes(std::string path) {
    std::replace(path.begin(), path.end(), '\\', '/');
    return path;
}

bool startsWithPath(const std::string& path, const std::string& root) {
    if (root.empty() || path.size() <= root.size() || path[root.size()] != '/') return false;
    for (size_t i = 0; i < root.size(); ++i) {
        char a = path[i], b = root[i];
#ifdef _WIN32
        if (a >= 'A' && a <= 'Z') a = static_cast<char>(a - 'A' + 'a');
        if (b >= 'A' && b <= 'Z') b = static_cast<char>(b - 'A' + 'a');
#endif
        if (a != b) return false;
    }
    return true;
}

std::string encoded(const std::string& path) {
    static const char* kHex = "0123456789ABCDEF";
    std::string out;
    for (const char c : path) {
        const auto u = static_cast<unsigned char>(c);
        if (u <= 0x20 || u >= 0x7f || c == '%' || c == '#' || c == '?' || c == '"' || c == '<' || c == '>') {
            out += '%';
            out += kHex[u >> 4];
            out += kHex[u & 15];
        } else {
            out += c;
        }
    }
    return out;
}

std::string readText(const std::string& path) {
    std::ifstream in(std::filesystem::path(std::u8string(path.begin(), path.end())), std::ios::binary);
    if (!in) return {};
    return std::string((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
}

bool searchLines(const std::string& text, const Call& c, std::string& list) {
    std::string query = c.str("query");
    if (!c.flag("isRegex")) query = std::regex_replace(query, std::regex(R"([.*+?^${}()|[\]\\])"), "\\$&");
    std::regex wanted;
    try {
        auto flags = std::regex::ECMAScript;
        if (!c.flag("caseSensitive")) flags |= std::regex::icase;
        wanted = std::regex(query, flags);
    } catch (const std::regex_error&) {
        return false;
    }
    int64_t line = 0;
    for (size_t at = 0; at <= text.size(); ++line) {
        const size_t end = std::min(text.find('\n', at), text.size());
        const std::string one = text.substr(at, end - at);
        at = end + 1;
        // (std::regex goes deep on a long line, as a bundle's one is.)
        if (one.size() > 20000 || !std::regex_search(one, wanted)) continue;
        if (!list.empty()) list += ",";
        list += object([&](JsonOut& j) { j.key("lineNumber").integer(line).key("lineContent").string(one); });
    }
    return true;
}

}  // namespace bro::cdp
