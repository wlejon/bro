// CSS.px(), CSS.percent() and the others (CSS Typed OM's numeric factories):
// each makes a CSSUnitValue of its unit, which the scroll-driven animation API
// takes and gives.

#include "bronze_host/host_builder.h"
#include "bronze_host/host_values.h"
#include "bronze_host/host_web_animations_internal.h"

#include <cmath>
#include <span>
#include <string>

namespace bro::bronze_host {

void defineUnitFactories(ObjectBuilder& css) {
    // The function's name; the unit is the same in lower case.
    static constexpr const char* kUnits[] = {
        "number", "percent", "cap", "ch", "em", "ex", "ic", "lh", "rcap", "rch", "rem", "rex", "ric", "rlh",
        "vw", "vh", "vi", "vb", "vmin", "vmax", "svw", "svh", "svi", "svb", "svmin", "svmax",
        "lvw", "lvh", "lvi", "lvb", "lvmin", "lvmax", "dvw", "dvh", "dvi", "dvb", "dvmin", "dvmax",
        "cqw", "cqh", "cqi", "cqb", "cqmin", "cqmax", "cm", "mm", "Q", "in", "pt", "pc", "px",
        "deg", "grad", "rad", "turn", "s", "ms", "Hz", "kHz", "dpi", "dpcm", "dppx", "fr"};
    for (const char* name : kUnits) {
        std::string unit(name);
        for (char& c : unit)
            if (c >= 'A' && c <= 'Z') c = static_cast<char>(c + ('a' - 'A'));
        css.def(name, 1, [unit](Value, std::span<const Value> a) -> Value {
            const double v = a.empty() ? std::nan("") : ev::toDouble(a[0]);
            if (!std::isfinite(v)) return ev::throwTypeError("CSS." + unit + ": a finite number is needed");
            return makeUnitValue(v, unit.c_str());
        });
    }
}

}  // namespace bro::bronze_host
