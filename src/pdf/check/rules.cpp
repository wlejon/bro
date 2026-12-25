#include "pdf/check/rules.h"

namespace bro::pdf::check {

std::span<const Rule> rules() {
    static constexpr Rule all[] = {
#define X(name, standards, a, ua, text) Rule{static_cast<uint8_t>(standards), a, ua, text},
        BRO_PDF_RULES(X)
#undef X
    };
    return all;
}

} // namespace bro::pdf::check
