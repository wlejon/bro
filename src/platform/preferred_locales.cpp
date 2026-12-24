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
#else
#include <SDL3/SDL_locale.h>
#include <SDL3/SDL_stdinc.h>
#endif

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
    std::vector<std::string> out;
    int count = 0;
    SDL_Locale** list = SDL_GetPreferredLocales(&count);
    if (!list) return out;
    for (int i = 0; i < count && list[i]; ++i) {
        if (!list[i]->language) continue;
        std::string tag = list[i]->language;
        if (list[i]->country && *list[i]->country) tag += std::string("-") + list[i]->country;
        out.push_back(tag);
    }
    SDL_free(list);
    return out;
}
#endif

} // namespace bro::platform
