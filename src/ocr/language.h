#pragma once

// What letters are likely to follow others in a language, from its commonest
// words and the machine's word lists (Hunspell's, or /usr/share/dict).

#include <array>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <unordered_set>
#include <vector>

namespace bro::ocr {

class Language {
public:
    /// "en", "de", "fr", "es", or several with a plus; of others the letters and
    /// words of the machine's dictionary, where it has one.
    static std::shared_ptr<const Language> of(const std::string& name);

    /// How unlikely `c` is after `a` and `b`, in nats; a space stands for a word's ends.
    float cost(char32_t a, char32_t b, char32_t c) const;
    bool knows(std::u32string_view word) const;
    /// A dictionary of the machine's was found: a word it does not know is likely a mistake.
    bool complete() const { return complete_; }
    /// What is looked for on a page.
    const std::u32string& characters() const { return characters_; }

private:
    static constexpr int kLetters = 72;
    explicit Language(const std::string& name);
    void learn(std::u32string_view word, float weight);
    void dictionary(const std::string& name);
    int letter(char32_t c) const;   // 0 for none
    size_t at(int a, int b, int c) const { return (static_cast<size_t>(a) * kLetters + static_cast<size_t>(b)) * kLetters + static_cast<size_t>(c); }

    std::u32string letters_, characters_;
    std::vector<float> three_;      // counts, then costs
    std::unordered_set<std::u32string> words_;
    std::vector<std::pair<std::u32string, std::u32string>> suffixes_, prefixes_;   // added, in place of
    std::array<uint8_t, 0x250> index_{};   // letter() of these, once all letters are known
    bool indexed_ = false;
    bool complete_ = false;
};

} // namespace bro::ocr
