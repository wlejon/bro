// std::from_chars for doubles and floats, on every C++ library: Apple's has
// none before macOS 26, neither in its headers nor in the system it runs on, so
// there strtod reads the number, in the C locale, once its end is found.
#pragma once

#include <cerrno>
#include <charconv>
#include <system_error>
#include <type_traits>

#if defined(__APPLE__)
#include <cmath>
#include <cstring>
#include <string>
#include <xlocale.h>
#endif

namespace bro::util {

#if defined(__APPLE__)
// Where the number at `first` ends (from_chars' general format): `first` where there is none.
inline const char* numberEnd(const char* first, const char* last) {
    const char* p = first;
    const auto word = [&](const char* w) {
        const char* q = p;
        for (; *w; ++w, ++q)
            if (q == last || (*q | 0x20) != *w) return false;
        p = q;
        return true;
    };
    const auto digits = [&] {
        const char* from = p;
        while (p != last && *p >= '0' && *p <= '9') ++p;
        return p - from;
    };
    if (p != last && *p == '-') ++p;
    if (word("infinity") || word("inf") || word("nan")) return p;
    auto count = digits();
    if (p != last && *p == '.') {
        ++p;
        count += digits();
    }
    if (!count) return first;
    if (p != last && (*p | 0x20) == 'e') {
        const char* mantissa = p++;
        if (p != last && (*p == '+' || *p == '-')) ++p;
        if (!digits()) p = mantissa;
    }
    return p;
}
#endif

/** As std::from_chars: `out` is left as it was where there is no number, or one out of range. */
template <class T>
    requires std::is_floating_point_v<T>
std::from_chars_result from_chars(const char* first, const char* last, T& out) {
#if defined(__APPLE__)
    const char* end = numberEnd(first, last);
    if (end == first) return {first, std::errc::invalid_argument};
    char few[64];
    std::string many;
    const size_t n = static_cast<size_t>(end - first);
    const char* text = few;
    if (n < sizeof few) {
        std::memcpy(few, first, n);
        few[n] = 0;
    } else {
        many.assign(first, end);
        text = many.c_str();
    }
    const int before = errno;
    errno = 0;
    T v;
    if constexpr (std::is_same_v<T, float>) v = strtof_l(text, nullptr, nullptr);
    else v = static_cast<T>(strtod_l(text, nullptr, nullptr));
    // (a subnormal is told of as out of range too, and is none the worse)
    const bool out_of_range = errno == ERANGE && (std::isinf(v) || v == 0);
    errno = before;
    if (out_of_range) return {end, std::errc::result_out_of_range};
    out = v;
    return {end, std::errc{}};
#else
    return std::from_chars(first, last, out);
#endif
}

}  // namespace bro::util
