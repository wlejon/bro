#include "platform/preferred_locales.h"

#if defined(_WIN32)
#include "platform/desktop_platform.h"
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <cwchar>
#elif defined(__APPLE__)
#include <CoreFoundation/CoreFoundation.h>
#endif

#include <algorithm>
#include <cstdlib>

namespace bro::platform {

#if defined(_WIN32)
std::vector<std::string> preferredLocales() {
    // The languages of Settings > Language, in the user's order.
    std::vector<std::string> out;
    ULONG count = 0, chars = 0;
    if (!GetUserPreferredUILanguages(MUI_LANGUAGE_NAME, &count, nullptr, &chars) || !chars) return out;
    std::wstring list(chars, L'\0');
    if (!GetUserPreferredUILanguages(MUI_LANGUAGE_NAME, &count, list.data(), &chars)) return out;
    for (const wchar_t* p = list.c_str(); *p; p += std::wcslen(p) + 1) out.push_back(desktop::wideToUtf8(p));
    return out;
}
#elif defined(__APPLE__)
std::vector<std::string> preferredLocales() {
    // The languages of Settings > Language & Region, in the user's order.
    std::vector<std::string> out;
    CFArrayRef list = CFLocaleCopyPreferredLanguages();
    if (!list) return out;
    for (CFIndex i = 0; i < CFArrayGetCount(list); ++i) {
        char tag[64];
        if (CFStringGetCString(static_cast<CFStringRef>(CFArrayGetValueAtIndex(list, i)), tag, sizeof tag, kCFStringEncodingUTF8))
            out.emplace_back(tag);
    }
    CFRelease(list);
    return out;
}
#else
std::vector<std::string> preferredLocales() {
    auto env = [](const char* name) {
        const char* v = std::getenv(name);
        return std::string(v ? v : "");
    };
    std::string locale = env("LC_ALL");
    if (locale.empty()) locale = env("LC_MESSAGES");
    if (locale.empty()) locale = env("LANG");
    return localesFromEnvironment(env("LANGUAGE"), locale);
}
#endif

std::vector<std::string> localesFromEnvironment(const std::string& language, const std::string& locale) {
    std::vector<std::string> out;
    auto add = [&out](std::string tag) {
        tag = tag.substr(0, tag.find_first_of(".@"));
        if (tag.empty() || tag == "C" || tag == "POSIX") return;
        std::replace(tag.begin(), tag.end(), '_', '-');
        if (std::find(out.begin(), out.end(), tag) == out.end()) out.push_back(std::move(tag));
    };
    add(locale);
    if (out.empty()) return out;
    out.clear();
    for (size_t at = 0; at < language.size();) {
        const size_t end = std::min(language.find(':', at), language.size());
        add(language.substr(at, end - at));
        at = end + 1;
    }
    add(locale);
    return out;
}

} // namespace bro::platform
