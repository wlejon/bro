// Intl.DateTimeFormat and Intl.RelativeTimeFormat, and Date's toLocale*String.

#include "bronze_host/host_intl_internal.h"
#include "embed/embed_repeatable.h"
#include "embed/embed_time.h"

#include <chrono>
#include <cmath>
#include <functional>
#include <string>
#include <vector>

namespace bro::bronze_host {

namespace {

struct DateTimeOptions {
    std::string locale = "en-US";
    util::DateRequest req;
    std::string timeZone;      // empty: the system's
    std::string timeZoneName;  // "short" ...: written after the time
    bool defaults = false;     // no field was asked for: a Temporal object shows what it has
    // The options as given, for resolvedOptions.
    std::string dateStyle, timeStyle;
    std::vector<std::pair<std::string, std::string>> fields;
};

// The fields asked for (year, month: 'long', hour12, dateStyle, ...).
// `defaults` is what toLocaleDateString / toLocaleTimeString / toLocaleString
// add when none of a kind was asked for.
DateTimeOptions parseDateTimeOptions(std::span<const Value> a, bool defDate = true, bool defTime = false) {
    DateTimeOptions opt;
    opt.locale = pickLocale(a, 0);
    util::DateRequest& r = opt.req;
    if (a.size() > 1 && ev::isObject(a[1])) {
        const Value& o = a[1];  // the rooted slot, current across the reads
        auto str = [&](const char* k) { Value v = ev::getProperty(o, k); return ev::isString(v) ? ev::toUtf8(v) : std::string(); };
        auto field = [&](const char* k) {
            std::string v = str(k);
            if (!v.empty()) opt.fields.emplace_back(k, v);
            return v;
        };
        const std::string weekday = field("weekday"), year = field("year"), month = field("month"), day = field("day");
        const std::string hour = field("hour"), minute = field("minute"), second = field("second");
        r.month = !month.empty();
        r.monthStyle = month == "long" ? 'l' : month == "short" ? 's' : month == "narrow" ? '1' : 'n';
        r.weekday = !weekday.empty();
        r.weekdayStyle = weekday == "long" ? 'l' : weekday == "narrow" ? '1' : 's';
        r.year = !year.empty();
        r.day = !day.empty();
        r.hour = !hour.empty();
        r.minute = !minute.empty();
        r.second = !second.empty();
        r.twoDigitYear = year == "2-digit";
        r.twoDigitMonth = month == "2-digit";
        r.twoDigitDay = day == "2-digit";
        r.twoDigitHour = hour == "2-digit";
        Value h12 = ev::getProperty(o, "hour12");
        if (ev::isBool(h12)) r.hourCycle = ev::toBool(h12) ? 12 : 24;
        const std::string hc = str("hourCycle");
        if (r.hourCycle == 0 && !hc.empty()) r.hourCycle = (hc == "h11" || hc == "h12") ? 12 : 24;
        opt.timeZoneName = str("timeZoneName");
        if (const std::string zone = str("timeZone"); !zone.empty()) {
            if (!ev::resolveTimeZone(zone, opt.timeZone)) ev::throwRangeError("Invalid time zone specified: " + zone);
        }
        opt.dateStyle = str("dateStyle");
        opt.timeStyle = str("timeStyle");
        if (!opt.dateStyle.empty()) {
            r.year = r.month = r.day = true;
            r.monthStyle = opt.dateStyle == "short" ? 'n' : opt.dateStyle == "medium" ? 's' : 'l';
            r.weekday = opt.dateStyle == "full";
            if (r.weekday) r.weekdayStyle = 'l';
        }
        if (!opt.timeStyle.empty()) {
            r.hour = r.minute = true;
            r.second = opt.timeStyle != "short";
            if (opt.timeStyle == "full" || opt.timeStyle == "long") opt.timeZoneName = "short";
        }
    }
    const bool anyDate = r.year || r.month || r.day || r.weekday;
    const bool anyTime = r.hour || r.minute || r.second;
    if (!anyDate && !anyTime) {
        opt.defaults = true;
        if (defDate) r.year = r.month = r.day = true;
        if (defTime) r.hour = r.minute = r.second = true;
    }
    return opt;
}

// What is to be shown: a time, and for a Temporal object which fields it has.
struct Moment {
    double ms = 0;
    bool temporal = false;
    ev::TemporalParts has;
};

util::DateFields fieldsOf(int64_t localSeconds) {
    using namespace std::chrono;
    const sys_seconds at{seconds(localSeconds)};
    const sys_days date = floor<days>(at);
    const year_month_day ymd(date);
    const auto inDay = static_cast<int>((at - date).count());
    util::DateFields f;
    f.year = static_cast<int>(ymd.year());
    f.month = static_cast<int>(static_cast<unsigned>(ymd.month())) - 1;
    f.day = static_cast<int>(static_cast<unsigned>(ymd.day()));
    f.weekday = static_cast<int>(weekday(date).c_encoding());
    f.hour = inDay / 3600;
    f.minute = inDay / 60 % 60;
    f.second = inDay % 60;
    return f;
}

// Of the fields asked for, those a Temporal object has; all it has when none was asked for.
util::DateRequest fieldsShown(const DateTimeOptions& opt, const ev::TemporalParts& has) {
    util::DateRequest r = opt.req;
    if (opt.defaults) {
        r.year = has.year;
        r.month = has.month;
        r.day = has.day;
        r.hour = r.minute = r.second = has.time;
        return r;
    }
    r.year = r.year && has.year;
    r.month = r.month && has.month;
    r.day = r.day && has.day;
    r.weekday = r.weekday && has.year && has.month && has.day;
    r.hour = r.hour && has.time;
    r.minute = r.minute && has.time;
    r.second = r.second && has.time;
    if (!(r.year || r.month || r.day || r.weekday || r.hour || r.minute || r.second))
        ev::throwTypeError("the format has no field that this Temporal object has");
    return r;
}

std::vector<util::DatePart> partsOf(const Moment& m, const DateTimeOptions& opt) {
    const util::DateRequest req = m.temporal ? fieldsShown(opt, m.has) : opt.req;
    // A plain date or time is no moment: it is shown as it is written, in no zone.
    const bool plain = m.temporal && !m.has.exact;
    const std::string zone = plain ? "UTC" : opt.timeZone.empty() ? ev::defaultTimeZone() : opt.timeZone;
    const double local = m.ms + ev::timeZoneOffsetMs(m.ms, zone);
    std::vector<util::DatePart> parts = util::formatDateParts(fieldsOf(static_cast<int64_t>(std::floor(local / 1000.0))), req, localeDataFor(opt.locale));
    if (!opt.timeZoneName.empty() && !plain) {
        parts.push_back({"literal", req.hour || req.minute || req.second ? " " : ", "});
        parts.push_back({"timeZoneName", opt.timeZoneName == "long" ? ev::timeZoneLongName(m.ms, zone) : ev::timeZoneAbbreviation(m.ms, zone)});
    }
    return parts;
}

// The largest time a Date holds, either side of 1970.
bool isDate(double ms) { return std::abs(ms) <= 8.64e15; }

// A Date, a number of ms, a Temporal object, or now.
Moment dateArgument(std::span<const Value> a) {
    Moment m;
    if (a.empty() || ev::isUndefined(a[0])) m.ms = ev::wallClockMs();
    else if (ev::temporalParts(a[0], m.has)) { m.temporal = true; m.ms = m.has.ms; }
    else m.ms = ev::toDouble(a[0]);
    if (!isDate(m.ms)) ev::throwRangeError("Invalid time value");
    return m;
}

bool sameKind(const Moment& a, const Moment& b) {
    return a.temporal == b.temporal && a.has.year == b.has.year && a.has.month == b.has.month && a.has.day == b.has.day &&
           a.has.time == b.has.time && a.has.exact == b.has.exact;
}

std::string joined(const std::vector<util::DatePart>& parts) {
    std::string out;
    for (const util::DatePart& p : parts) out += p.text;
    return out;
}

Value partsValue(const std::vector<util::DatePart>& parts) {
    std::function<Value(size_t)> one = [&parts](size_t i) -> Value {
        ObjectBuilder p;
        p.set("type", ev::fromUtf8(parts[i].type));
        p.set("value", ev::fromUtf8(parts[i].text));
        return p.get();
    };
    return hostArrayOf(parts.size(), one);
}

// ---- relative time ----------------------------------------------------------

struct Unit { const char *name, *shortOne, *shortMany; };
constexpr Unit kUnits[] = {{"second", "sec.", "sec."}, {"minute", "min.", "min."}, {"hour", "hr.", "hr."}, {"day", "day", "days"},
                           {"week", "wk.", "wk."}, {"month", "mo.", "mo."}, {"quarter", "qtr.", "qtrs."}, {"year", "yr.", "yr."}};

std::string relativeText(double v, std::string unit, bool words, bool longStyle, const util::LocaleData& locale) {
    if (!unit.empty() && unit.back() == 's') unit.pop_back();
    const Unit* u = nullptr;
    for (const Unit& k : kUnits) if (unit == k.name) u = &k;
    if (!u) ev::throwRangeError("Invalid unit argument for format() '" + unit + "'");
    if (!std::isfinite(v)) ev::throwRangeError("Invalid value for RelativeTimeFormat");
    if (words) {
        if (unit == "day" && std::abs(v) == 1) return v < 0 ? "yesterday" : "tomorrow";
        if (unit == "day" && v == 0) return "today";
        if (unit == "second" && v == 0) return "now";
        const std::string name = longStyle ? unit : u->shortOne;
        if (v == 0) return "this " + name;
        if (unit != "second" && unit != "minute" && unit != "hour" && std::abs(v) == 1) return (v < 0 ? "last " : "next ") + name;
    }
    const double count = std::round(std::abs(v) * 1000.0) / 1000.0;
    char digits[64];
    std::snprintf(digits, sizeof digits, "%.3f", count);
    std::string text = digits;
    text.erase(text.find_last_not_of('0') + 1);
    if (text.back() == '.') text.pop_back();
    const size_t dot = text.find('.');
    text = util::groupDigits(text.substr(0, dot), locale) + (dot == std::string::npos ? "" : text.substr(dot));
    const std::string name = longStyle ? (count == 1 ? unit : unit + "s") : (count == 1 ? u->shortOne : u->shortMany);
    return std::signbit(v) ? text + " " + name + " ago" : "in " + text + " " + name;
}

}  // namespace

Value makeDateTimeFormat(std::span<const Value> a) {
    const DateTimeOptions opt = parseDateTimeOptions(a);
    ObjectBuilder b;
    b.def("format", 1, [opt](Value, std::span<const Value> args) { return ev::fromUtf8(joined(partsOf(dateArgument(args), opt))); });
    b.def("formatToParts", 1, [opt](Value, std::span<const Value> args) { return partsValue(partsOf(dateArgument(args), opt)); });
    // The two dates, whole, or one when they read the same.
    b.def("formatRange", 2, [opt](Value, std::span<const Value> args) {
        if (args.size() < 2 || ev::isUndefined(args[0]) || ev::isUndefined(args[1])) ev::throwTypeError("formatRange takes a start and an end");
        const Moment from = dateArgument(args), to = dateArgument(args.subspan(1));
        if (!sameKind(from, to)) ev::throwTypeError("formatRange takes two dates of one kind");
        const std::string first = joined(partsOf(from, opt)), last = joined(partsOf(to, opt));
        return ev::fromUtf8(first == last ? first : first + " \xE2\x80\x93 " + last);
    });
    b.def("resolvedOptions", 0, [opt](Value, std::span<const Value>) {
        ObjectBuilder r;
        r.set("locale", ev::fromUtf8(opt.locale));
        r.set("calendar", ev::fromUtf8("gregory"));
        r.set("numberingSystem", ev::fromUtf8("latn"));
        r.set("timeZone", ev::fromUtf8(opt.timeZone.empty() ? ev::defaultTimeZone() : opt.timeZone));
        if (opt.req.hour) {
            const bool h12 = opt.req.hourCycle == 12 || (opt.req.hourCycle == 0 && localeDataFor(opt.locale).h12);
            r.set("hourCycle", ev::fromUtf8(h12 ? "h12" : "h23"));
            r.set("hour12", ev::fromBool(h12));
        }
        for (const auto& [name, value] : opt.fields) r.set(name.c_str(), ev::fromUtf8(value));
        if (opt.fields.empty() && opt.dateStyle.empty() && opt.timeStyle.empty())
            for (const char* name : {"year", "month", "day"}) r.set(name, ev::fromUtf8("numeric"));
        if (!opt.timeZoneName.empty()) r.set("timeZoneName", ev::fromUtf8(opt.timeZoneName));
        if (!opt.dateStyle.empty()) r.set("dateStyle", ev::fromUtf8(opt.dateStyle));
        if (!opt.timeStyle.empty()) r.set("timeStyle", ev::fromUtf8(opt.timeStyle));
        return r.get();
    });
    return b.get();
}

Value makeRelativeTimeFormat(std::span<const Value> a) {
    const std::string loc = pickLocale(a, 0);
    std::string numeric = "always", style = "long";
    if (a.size() > 1 && ev::isObject(a[1])) {
        if (Value v = ev::getProperty(a[1], "numeric"); ev::isString(v)) numeric = ev::toUtf8(v);
        if (Value v = ev::getProperty(a[1], "style"); ev::isString(v)) style = ev::toUtf8(v);
    }
    ObjectBuilder b;
    b.def("format", 2, [loc, numeric, style](Value, std::span<const Value> args) {
        const double v = args.empty() ? std::nan("") : ev::toDouble(args[0]);
        return ev::fromUtf8(relativeText(v, args.size() > 1 ? ev::toUtf8(args[1]) : std::string(), numeric == "auto", style == "long", localeDataFor(loc)));
    });
    defFormatToPartsViaFormat(b, 2);
    b.def("resolvedOptions", 0, [loc, numeric, style](Value, std::span<const Value>) {
        ObjectBuilder r;
        r.set("locale", ev::fromUtf8(loc));
        r.set("numeric", ev::fromUtf8(numeric));
        r.set("style", ev::fromUtf8(style));
        return r.get();
    });
    return b.get();
}

void installDateLocaleMethods() {
    // The fields asked for, else the date, the time, or both.
    auto method = [](bool date, bool time) {
        return [date, time](Value self, std::span<const Value> a) -> Value {
            Moment m;
            m.ms = ev::toDouble(self);
            if (!isDate(m.ms)) return ev::fromUtf8("Invalid Date");
            return ev::fromUtf8(joined(partsOf(m, parseDateTimeOptions(a, date, time))));
        };
    };
    ev::setLocaleMethod(ev::LocaleMethod::DateToLocaleString, method(true, true));
    ev::setLocaleMethod(ev::LocaleMethod::DateToLocaleDateString, method(true, false));
    ev::setLocaleMethod(ev::LocaleMethod::DateToLocaleTimeString, method(false, true));
}

}  // namespace bro::bronze_host
