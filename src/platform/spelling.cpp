#include "platform/spelling.h"

#include <cctype>

namespace bro::platform::spelling {

namespace {

std::string lowered(std::string s) {
    for (char& c : s) c = c == '_' ? '-' : static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

}  // namespace

std::string choose(const std::vector<std::string>& have, const std::vector<std::string>& wanted) {
    for (const std::string& w : wanted) {
        const std::string tag = lowered(w), language = tag.substr(0, tag.find('-'));
        const std::string* near = nullptr;
        for (const std::string& h : have) {
            const std::string is = lowered(h);
            if (is == tag) return h;
            if (!near && is.substr(0, is.find('-')) == language) near = &h;
        }
        if (near) return *near;
    }
    return {};
}

#if !defined(_WIN32) && !defined(__APPLE__)
std::vector<std::string> languages() { return {}; }
std::vector<std::string> wrong(const std::vector<std::string>&, const std::string&) { return {}; }
std::vector<std::string> suggest(const std::string&, const std::string&) { return {}; }
#endif

}  // namespace bro::platform::spelling
