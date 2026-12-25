#include "platform/speech.h"

#include <algorithm>
#include <cctype>

namespace bro::platform::speech {

namespace {

std::string lowered(std::string s) {
    for (char& c : s) c = c == '_' ? '-' : static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

}  // namespace

std::vector<Word> wordsOf(const std::string& text) {
    std::vector<Word> words;
    bool inWord = false;
    uint32_t index = 0;
    for (size_t i = 0; i < text.size();) {
        const auto lead = static_cast<unsigned char>(text[i]);
        const size_t bytes = std::min<size_t>(text.size() - i, lead < 0xC0 ? 1 : lead < 0xE0 ? 2 : lead < 0xF0 ? 3 : 4);
        const bool space = bytes == 1 && (lead <= 0x20);
        const uint32_t units = bytes == 4 ? 2 : 1;
        if (space) {
            inWord = false;
        } else {
            if (!inWord) words.push_back({i, 0, index, 0});
            inWord = true;
            words.back().bytes += bytes;
            words.back().length += units;
        }
        index += units;
        i += bytes;
    }
    return words;
}

const Voice* chooseVoice(const std::vector<Voice>& all, const Request& request) {
    if (all.empty()) return nullptr;
    for (const Voice& v : all)
        if (!request.voice.empty() && v.id == request.voice) return &v;
    const Voice* standard = &all.front();
    for (const Voice& v : all)
        if (v.isDefault) standard = &v;
    if (request.lang.empty()) return standard;
    const std::string want = lowered(request.lang), language = want.substr(0, want.find('-'));
    auto rank = [&](const Voice& v) {
        const std::string has = lowered(v.lang);
        return has == want ? 2 : has.substr(0, has.find('-')) == language ? 1 : 0;
    };
    const Voice* best = standard;
    for (const Voice& v : all)
        if (rank(v) > rank(*best)) best = &v;
    return best;
}

#ifndef __APPLE__
bool pump() { return false; }
#endif

#if defined(_WIN32) || defined(__APPLE__)
bool speaksItself() { return false; }
bool speak(uint64_t, const Request&) { return false; }
void stop() {}
void pause() {}
void resume() {}
std::vector<Spoken> takeSpoken() { return {}; }
#endif

}  // namespace bro::platform::speech
