#include "platform/clipboard_html.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace bro::platform {

namespace {

constexpr char kCharset[] = "<meta charset=\"utf-8\">";

void putUtf8(std::string& out, uint32_t c) {
    if (c < 0x80) {
        out += static_cast<char>(c);
    } else if (c < 0x800) {
        out += static_cast<char>(0xC0 | (c >> 6));
        out += static_cast<char>(0x80 | (c & 0x3F));
    } else if (c < 0x10000) {
        out += static_cast<char>(0xE0 | (c >> 12));
        out += static_cast<char>(0x80 | ((c >> 6) & 0x3F));
        out += static_cast<char>(0x80 | (c & 0x3F));
    } else {
        out += static_cast<char>(0xF0 | (c >> 18));
        out += static_cast<char>(0x80 | ((c >> 12) & 0x3F));
        out += static_cast<char>(0x80 | ((c >> 6) & 0x3F));
        out += static_cast<char>(0x80 | (c & 0x3F));
    }
}

std::string fromUtf16(const std::vector<uint8_t>& b, bool bigEndian) {
    std::string out;
    const auto unit = [&](size_t i) -> uint32_t {
        return bigEndian ? (uint32_t(b[i]) << 8) | b[i + 1] : (uint32_t(b[i + 1]) << 8) | b[i];
    };
    for (size_t i = 2; i + 1 < b.size(); i += 2) {
        uint32_t c = unit(i);
        if (c == 0) break;
        if (c >= 0xD800 && c < 0xE000) {
            const uint32_t low = c < 0xDC00 && i + 3 < b.size() ? unit(i + 2) : 0;
            if (low >= 0xDC00 && low < 0xE000) {
                c = 0x10000 + ((c - 0xD800) << 10) + (low - 0xDC00);
                i += 2;
            } else {
                c = 0xFFFD;
            }
        }
        putUtf8(out, c);
    }
    return out;
}

}  // namespace

std::string htmlFormatOf(const std::string& fragment) {
    const std::string open = "<html><body>\r\n<!--StartFragment-->", close = "<!--EndFragment-->\r\n</body></html>";
    // Ten digits each, so that the header's own length is known.
    const auto header = [](size_t start, size_t end, size_t from, size_t to) {
        char buf[160];
        std::snprintf(buf, sizeof buf,
                      "Version:0.9\r\nStartHTML:%010zu\r\nEndHTML:%010zu\r\nStartFragment:%010zu\r\nEndFragment:%010zu\r\n",
                      start, end, from, to);
        return std::string(buf);
    };
    const size_t start = header(0, 0, 0, 0).size(), from = start + open.size(), to = from + fragment.size();
    return header(start, to + close.size(), from, to) + open + fragment + close;
}

std::string htmlFormatFragment(const std::vector<uint8_t>& block) {
    const std::string s(block.begin(), std::find(block.begin(), block.end(), uint8_t{0}));
    const size_t markup = std::min(s.find('<'), s.size());
    const auto offset = [&](const char* key) -> size_t {
        const size_t at = s.find(key);
        if (at == std::string::npos || at >= markup) return std::string::npos;
        const long long v = std::strtoll(s.c_str() + at + std::strlen(key), nullptr, 10);
        return v < 0 ? std::string::npos : static_cast<size_t>(v);
    };
    const size_t from = offset("StartFragment:"), to = offset("EndFragment:");
    if (from > to || to > s.size()) return s.substr(markup);
    return s.substr(from, to - from);
}

std::string markupOffered(const std::string& fragment) { return kCharset + fragment; }

std::string markupReceived(const std::vector<uint8_t>& bytes) {
    if (bytes.size() >= 2 && bytes[0] == 0xFF && bytes[1] == 0xFE) return fromUtf16(bytes, false);
    if (bytes.size() >= 2 && bytes[0] == 0xFE && bytes[1] == 0xFF) return fromUtf16(bytes, true);
    std::string s(bytes.begin(), std::find(bytes.begin(), bytes.end(), uint8_t{0}));
    if (s.rfind("\xEF\xBB\xBF", 0) == 0) s.erase(0, 3);
    if (s.rfind(kCharset, 0) == 0) s.erase(0, sizeof kCharset - 1);
    return s;
}

}  // namespace bro::platform
