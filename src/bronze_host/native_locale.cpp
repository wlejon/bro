// bro.locale (docs/locale-api.js): the viewer's language and region as the
// engine resolved them (engine/locale_prefs.h): the locale pages format in,
// the clock, the date's order, the week's first day, units and temperature,
// with each read as it is now (window's languagechange says it changed), and
// measures written the viewer's way.
#include "bronze_host/native_locale.h"

#include "bronze_host/host_builder.h"
#include "bronze_host/host_values.h"
#include "engine/locale_prefs.h"

#include <cmath>
#include <cstdio>
#include <string>

namespace bro::bronze_host {

namespace {

std::shared_ptr<const engine::ViewerLocale> loc() { return engine::viewerLocale(); }

// `v` to `digits` places in the viewer's locale ("1,5" in de).
std::string number(double v, int digits) {
    char buf[64];
    std::snprintf(buf, sizeof(buf), "%.*f", digits, v);
    std::string s = buf;
    const bool neg = !s.empty() && s[0] == '-';
    if (neg) s.erase(0, 1);
    const size_t dot = s.find('.');
    const std::string ip = dot == std::string::npos ? s : s.substr(0, dot);
    std::string out = (neg ? "-" : "") + util::groupDigits(ip, loc()->data);
    if (dot != std::string::npos) out += loc()->data.decimal + s.substr(dot + 1);
    return out;
}

double num(std::span<const Value> a, size_t i) { return a.size() > i && ev::isNumber(a[i]) ? ev::toDouble(a[i]) : 0.0; }
int places(std::span<const Value> a, size_t i, int def) {
    return a.size() > i && ev::isNumber(a[i]) ? std::max(0, std::min(6, static_cast<int>(ev::toDouble(a[i])))) : def;
}

}  // namespace

Value makeBroLocaleValue() {
    ObjectBuilder b;
    b.accessor("language", [](Value, std::span<const Value>) -> Value { return ev::fromUtf8(loc()->tag); });
    b.accessor("languages", [](Value, std::span<const Value>) -> Value {
        auto l = loc();
        return hostArrayOf(l->languages.size(), [&l](size_t i) { return ev::fromUtf8(l->languages[i]); });
    });
    b.accessor("hourCycle", [](Value, std::span<const Value>) -> Value { return ev::fromUtf8(loc()->data.h12 ? "h12" : "h23"); });
    b.accessor("dateOrder", [](Value, std::span<const Value>) -> Value {
        const char o = loc()->data.dateOrder;
        return ev::fromUtf8(o == 'M' ? "mdy" : o == 'Y' ? "ymd" : "dmy");
    });
    b.accessor("firstDayOfWeek", [](Value, std::span<const Value>) -> Value { return ev::fromDouble(loc()->data.firstDay); });
    b.accessor("units", [](Value, std::span<const Value>) -> Value { return ev::fromUtf8(loc()->imperial ? "imperial" : "metric"); });
    b.accessor("temperature", [](Value, std::span<const Value>) -> Value {
        return ev::fromUtf8(loc()->fahrenheit ? "fahrenheit" : "celsius");
    });
    b.accessor("decimal", [](Value, std::span<const Value>) -> Value { return ev::fromUtf8(loc()->data.decimal); });
    b.accessor("group", [](Value, std::span<const Value>) -> Value { return ev::fromUtf8(loc()->data.group); });

    // temperature(celsius, digits = 0): "21 °C" or "70 °F".
    b.def("formatTemperature", 2, [](Value, std::span<const Value> a) -> Value {
        const double c = num(a, 0);
        const bool f = loc()->fahrenheit;
        return ev::fromUtf8(number(f ? c * 9.0 / 5.0 + 32.0 : c, places(a, 1, 0)) + (f ? "\u00a0°F" : "\u00a0°C"));
    });
    // distance(metres, digits = 1): "850 m" / "1.2 km", or "930 ft" / "0.7 mi".
    b.def("formatDistance", 2, [](Value, std::span<const Value> a) -> Value {
        const double m = num(a, 0);
        const int d = places(a, 1, 1);
        if (loc()->imperial) {
            const double ft = m * 3.28084;
            if (std::abs(ft) < 1000.0) return ev::fromUtf8(number(ft, 0) + "\u00a0ft");
            return ev::fromUtf8(number(m / 1609.344, d) + "\u00a0mi");
        }
        if (std::abs(m) < 1000.0) return ev::fromUtf8(number(m, 0) + "\u00a0m");
        return ev::fromUtf8(number(m / 1000.0, d) + "\u00a0km");
    });
    // speed(metres a second, digits = 0): "36 km/h" or "22 mph".
    b.def("formatSpeed", 2, [](Value, std::span<const Value> a) -> Value {
        const double ms = num(a, 0);
        const bool imp = loc()->imperial;
        return ev::fromUtf8(number(imp ? ms * 2.236936 : ms * 3.6, places(a, 1, 0)) + (imp ? "\u00a0mph" : "\u00a0km/h"));
    });
    // mass(kilograms, digits = 1): "72.5 kg" or "159.8 lb".
    b.def("formatMass", 2, [](Value, std::span<const Value> a) -> Value {
        const double kg = num(a, 0);
        const bool imp = loc()->imperial;
        return ev::fromUtf8(number(imp ? kg * 2.204623 : kg, places(a, 1, 1)) + (imp ? "\u00a0lb" : "\u00a0kg"));
    });
    return b.get();
}

}  // namespace bro::bronze_host
