#include "platform/preferred_locales.h"

#include <SDL3/SDL_locale.h>
#include <SDL3/SDL_stdinc.h>

namespace bro::platform {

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

} // namespace bro::platform
