// spelling.h on Windows: the spell checking API of Windows 8 on, with the
// dictionaries Windows installs beside each language.
#include "platform/spelling.h"
#include "platform/desktop_platform.h"

#define WIN32_LEAN_AND_MEAN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <objbase.h>
#include <spellcheck.h>
#include <wrl/client.h>

#include <map>

namespace bro::platform::spelling {

namespace {

using Microsoft::WRL::ComPtr;

struct Checkers {
    ComPtr<ISpellCheckerFactory> factory;
    std::map<std::string, ComPtr<ISpellChecker>> byLanguage;
};

// Made at the first use and never released: at exit COM is gone before the
// statics are.
Checkers& checkers() {
    static Checkers* made = [] {
        auto* c = new Checkers;
        // Refused where the thread is in COM already, which serves as well.
        (void)CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
        (void)CoCreateInstance(__uuidof(SpellCheckerFactory), nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&c->factory));
        return c;
    }();
    return *made;
}

std::vector<std::string> strings(IEnumString* list) {
    std::vector<std::string> out;
    LPOLESTR s = nullptr;
    while (list && list->Next(1, &s, nullptr) == S_OK) {
        out.push_back(desktop::wideToUtf8(s));
        CoTaskMemFree(s);
    }
    return out;
}

ISpellChecker* checkerFor(const std::string& language) {
    Checkers& c = checkers();
    if (!c.factory) return nullptr;
    const auto [at, fresh] = c.byLanguage.try_emplace(language);
    if (fresh) {
        const std::wstring tag = desktop::utf8ToWide(language);
        BOOL has = FALSE;
        if (SUCCEEDED(c.factory->IsSupported(tag.c_str(), &has)) && has)
            (void)c.factory->CreateSpellChecker(tag.c_str(), &at->second);
    }
    return at->second.Get();
}

}  // namespace

std::vector<std::string> languages() {
    ComPtr<IEnumString> list;
    Checkers& c = checkers();
    if (!c.factory || FAILED(c.factory->get_SupportedLanguages(&list))) return {};
    return strings(list.Get());
}

std::vector<std::string> wrong(const std::vector<std::string>& words, const std::string& language) {
    std::vector<std::string> out;
    ISpellChecker* checker = checkerFor(language);
    if (!checker) return out;
    // Each call goes to another process, so they are asked about as one text,
    // a word on each line, and an error is the word it lies in.
    std::wstring text;
    std::vector<size_t> ends;
    ends.reserve(words.size());
    for (const std::string& word : words) {
        text += desktop::utf8ToWide(word);
        ends.push_back(text.size());
        text += L'\n';
    }
    ComPtr<IEnumSpellingError> errors;
    if (FAILED(checker->Check(text.c_str(), &errors)) || !errors) return out;
    ComPtr<ISpellingError> error;
    size_t word = 0, last = words.size();
    while (errors->Next(error.ReleaseAndGetAddressOf()) == S_OK) {
        ULONG start = 0;
        CORRECTIVE_ACTION action = CORRECTIVE_ACTION_NONE;
        // A word there twice running is a mistake in a text, not in a list.
        if (FAILED(error->get_StartIndex(&start)) || FAILED(error->get_CorrectiveAction(&action)) ||
            action == CORRECTIVE_ACTION_DELETE)
            continue;
        while (word < words.size() && ends[word] <= start) ++word;
        if (word == words.size()) break;
        if (word != last) out.push_back(words[word]);
        last = word;
    }
    return out;
}

std::vector<std::string> suggest(const std::string& word, const std::string& language) {
    ISpellChecker* checker = checkerFor(language);
    if (!checker) return {};
    const std::wstring text = desktop::utf8ToWide(word);
    std::vector<std::string> out;
    // What Windows would put right by itself ("teh") it does not suggest.
    ComPtr<IEnumSpellingError> errors;
    ComPtr<ISpellingError> first;
    if (SUCCEEDED(checker->Check(text.c_str(), &errors)) && errors && errors->Next(&first) == S_OK) {
        CORRECTIVE_ACTION action = CORRECTIVE_ACTION_NONE;
        LPWSTR right = nullptr;
        if (SUCCEEDED(first->get_CorrectiveAction(&action)) && action == CORRECTIVE_ACTION_REPLACE &&
            SUCCEEDED(first->get_Replacement(&right)) && right) {
            out.push_back(desktop::wideToUtf8(right));
            CoTaskMemFree(right);
        }
    }
    ComPtr<IEnumString> list;
    if (checker->Suggest(text.c_str(), &list) == S_OK)
        for (std::string& s : strings(list.Get()))
            if (out.empty() || s != out.front()) out.push_back(std::move(s));
    return out;
}

}  // namespace bro::platform::spelling
