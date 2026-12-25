// bro.spelling (docs/spelling-api.js): the system's own spell checker
// (platform/spelling.h), in the viewer's language unless one is named.
#include "bronze_host/host_bro_namespaces.h"
#include "bronze_host/host_builder.h"
#include "bronze_host/host_values.h"
#include "engine/locale_prefs.h"
#include "platform/spelling.h"

#include <string>
#include <vector>

namespace bro::bronze_host {

namespace {

namespace spelling = platform::spelling;

Value listOf(const std::vector<std::string>& all) {
    return hostArrayOf(all.size(), [&all](size_t i) { return ev::fromUtf8(all[i]); });
}

// The language of the argument at `i`: the system's nearest to the one named,
// or to the viewer's when none is.
std::string languageArg(std::span<const Value> a, size_t i) {
    const bool named = a.size() > i && !ev::isUndefined(a[i]) && !ev::isNull(a[i]);
    return spelling::choose(spelling::languages(),
                            named ? std::vector<std::string>{ev::toUtf8(a[i])} : engine::viewerLocale()->languages);
}

}  // namespace

void installSpellingApi(Value broRoot) {
    ev::Persistent root(broRoot);
    ObjectBuilder b;
    b.accessor("languages", [](Value, std::span<const Value>) -> Value { return listOf(spelling::languages()); });
    b.accessor("language", [](Value, std::span<const Value> a) -> Value { return ev::fromUtf8(languageArg(a, 0)); });
    b.def("wrong", 2, [](Value, std::span<const Value> a) -> Value {
        if (a.empty() || !ev::isObject(a[0])) return ev::throwTypeError("bro.spelling.wrong: a list of words is required");
        ev::Persistent list(a[0]);
        const std::string language = languageArg(a, 1);
        uint32_t n = 0;
        if (!lengthWithin(ev::toDouble(ev::getProperty(list.get(), "length")), kMaxHostListLength, n))
            return ev::throwTypeError("bro.spelling.wrong: a list of words is required");
        std::vector<std::string> words;
        words.reserve(n);
        for (uint32_t i = 0; i < n; ++i) words.push_back(ev::toUtf8(ev::getElement(list.get(), i)));
        return listOf(language.empty() ? std::vector<std::string>{} : spelling::wrong(words, language));
    });
    b.def("suggest", 2, [](Value, std::span<const Value> a) -> Value {
        if (a.empty() || ev::isUndefined(a[0])) return ev::throwTypeError("bro.spelling.suggest: a word is required");
        const std::string word = ev::toUtf8(a[0]), language = languageArg(a, 1);
        return listOf(language.empty() ? std::vector<std::string>{} : spelling::suggest(word, language));
    });
    ev::setProperty(root.get(), "spelling", b.get());
}

}  // namespace bro::bronze_host
