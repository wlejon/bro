// Number formats (`#,##0.00;[Red]-#,##0.00`, `yyyy-mm-dd h:mm AM/PM`, `# ?/?`)
// and the dates serial numbers are.

#include "office/sheet_book.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <limits>
#include <vector>

namespace bro::office {

namespace {

// Days from 1970-01-01, by the proleptic Gregorian calendar.
int64_t daysFromCivil(int64_t y, int64_t m, int64_t d) {
    y -= m <= 2;
    const int64_t era = (y >= 0 ? y : y - 399) / 400;
    const int64_t yoe = y - era * 400;
    const int64_t doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    return era * 146097 + yoe * 365 + yoe / 4 - yoe / 100 + doy - 719468;
}

void civilFromDays(int64_t z, int& year, int& month, int& day) {
    z += 719468;
    const int64_t era = (z >= 0 ? z : z - 146096) / 146097;
    const int64_t doe = z - era * 146097;
    const int64_t yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    const int64_t doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    const int64_t mp = (5 * doy + 2) / 153;
    day = static_cast<int>(doy - (153 * mp + 2) / 5 + 1);
    month = static_cast<int>(mp < 10 ? mp + 3 : mp - 9);
    year = static_cast<int>(yoe + era * 400 + (month <= 2 ? 1 : 0));
}

constexpr int64_t kEpoch1900 = -25568;  // 1899-12-31, serial 0
constexpr int64_t kEpoch1904 = -24107;  // 1904-01-01, serial 0

constexpr const char* kMonths[] = {"January", "February", "March",     "April",   "May",      "June",
                                   "July",    "August",   "September", "October", "November", "December"};
constexpr const char* kDays[] = {"Sunday", "Monday", "Tuesday", "Wednesday", "Thursday", "Friday", "Saturday"};

struct Piece {
    enum class Kind : uint8_t { Literal, Digit, Point, Comma, Percent, Exponent, Slash, Date, Elapsed, AmPm, SubSecond, Text, General };
    Kind kind = Kind::Literal;
    std::string text;  // the literal, or the run of letters or digit places
};

struct Section {
    std::vector<Piece> pieces;
    char compare[3] = {};  // "<", ">=", ...
    double bound = 0;
    bool conditional = false;
    bool date = false, time = false, text = false, number = false;
};

char lower(char c) { return c >= 'A' && c <= 'Z' ? static_cast<char>(c + 32) : c; }

bool startsWithNoCase(std::string_view s, std::string_view what) {
    if (s.size() < what.size()) return false;
    for (size_t i = 0; i < what.size(); ++i)
        if (lower(s[i]) != lower(what[i])) return false;
    return true;
}

Section parseSection(std::string_view s) {
    Section out;
    using K = Piece::Kind;
    const auto literal = [&](std::string_view t) {
        if (!out.pieces.empty() && out.pieces.back().kind == K::Literal) out.pieces.back().text += t;
        else out.pieces.push_back({K::Literal, std::string(t)});
    };
    for (size_t i = 0; i < s.size();) {
        const char c = s[i];
        const char l = lower(c);
        if (c == '"') {
            const size_t end = std::min(s.find('"', i + 1), s.size());
            literal(s.substr(i + 1, end - i - 1));
            i = end + 1;
        } else if (c == '\\') {
            if (i + 1 < s.size()) literal(s.substr(i + 1, 1));
            i += 2;
        } else if (c == '_') {  // the width of the next character
            literal(" ");
            i += 2;
        } else if (c == '*') {  // the next character fills the cell
            i += 2;
        } else if (c == '[') {
            const size_t end = std::min(s.find(']', i), s.size());
            const std::string_view in = s.substr(i + 1, end - i - 1);
            i = end + 1;
            if (in.empty()) continue;
            if (in[0] == '$') {
                literal(in.substr(1, in.find('-') == std::string_view::npos ? in.size() : in.find('-') - 1));
            } else if (in[0] == '<' || in[0] == '>' || in[0] == '=') {
                size_t n = in.size() > 1 && (in[1] == '=' || in[1] == '>') ? 2 : 1;
                for (size_t k = 0; k < n; ++k) out.compare[k] = in[k];
                out.bound = std::strtod(std::string(in.substr(n)).c_str(), nullptr);
                out.conditional = true;
            } else if (std::all_of(in.begin(), in.end(), [&](char x) { return lower(x) == lower(in[0]); }) &&
                       std::string_view("hms").find(lower(in[0])) != std::string_view::npos) {
                out.pieces.push_back({K::Elapsed, std::string(in.size(), lower(in[0]))});
                out.time = true;
            }  // colours and locales show nothing
        } else if (startsWithNoCase(s.substr(i), "general")) {
            out.pieces.push_back({K::General, {}});
            i += 7;
        } else if (startsWithNoCase(s.substr(i), "am/pm")) {
            out.pieces.push_back({K::AmPm, "AM/PM"});
            out.time = true;
            i += 5;
        } else if (startsWithNoCase(s.substr(i), "a/p")) {
            out.pieces.push_back({K::AmPm, "A/P"});
            out.time = true;
            i += 3;
        } else if (l == 'y' || l == 'm' || l == 'd' || l == 'h' || l == 's') {
            size_t n = 1;
            while (i + n < s.size() && lower(s[i + n]) == l) ++n;
            out.pieces.push_back({K::Date, std::string(n, l)});
            (l == 'h' || l == 's' ? out.time : out.date) = true;
            i += n;
            // .000 after seconds
            if (l == 's' && i + 1 < s.size() && s[i] == '.' && s[i + 1] == '0') {
                size_t z = 1;
                while (i + z < s.size() && s[i + z] == '0') ++z;
                out.pieces.push_back({K::SubSecond, std::string(z - 1, '0')});
                i += z;
            }
        } else if (c == '0' || c == '#' || c == '?') {
            size_t n = 1;
            while (i + n < s.size() && (s[i + n] == '0' || s[i + n] == '#' || s[i + n] == '?')) ++n;
            out.pieces.push_back({K::Digit, std::string(s.substr(i, n))});
            out.number = true;
            i += n;
        } else if (c == '.') {
            out.pieces.push_back({K::Point, {}});
            out.number = true;
            ++i;
        } else if (c == ',') {
            out.pieces.push_back({K::Comma, {}});
            ++i;
        } else if (c == '%') {
            out.pieces.push_back({K::Percent, {}});
            ++i;
        } else if (c == '/') {
            out.pieces.push_back({K::Slash, {}});
            ++i;
        } else if ((c == 'E' || c == 'e') && i + 1 < s.size() && (s[i + 1] == '+' || s[i + 1] == '-')) {
            out.pieces.push_back({K::Exponent, std::string(s.substr(i, 2))});
            i += 2;
        } else if (c == '@') {
            out.pieces.push_back({K::Text, {}});
            out.text = true;
            ++i;
        } else {
            literal(s.substr(i, 1));
            ++i;
        }
    }
    // An `m` beside hours or seconds is minutes.
    auto& p = out.pieces;
    const auto isTimeAt = [&](size_t i, char which) {
        return (p[i].kind == K::Date || p[i].kind == K::Elapsed) && p[i].text[0] == which;
    };
    for (size_t i = 0; i < p.size(); ++i) {
        if (p[i].kind != K::Date || p[i].text[0] != 'm' || p[i].text.size() > 2) continue;
        bool minutes = false;
        for (size_t j = i; j-- > 0;)
            if (p[j].kind == K::Date || p[j].kind == K::Elapsed) {
                minutes = isTimeAt(j, 'h');
                break;
            }
        for (size_t j = i + 1; !minutes && j < p.size(); ++j)
            if (p[j].kind == K::Date || p[j].kind == K::Elapsed) {
                minutes = isTimeAt(j, 's');
                break;
            }
        if (minutes) p[i].text.assign(p[i].text.size(), 'n');
    }
    if (out.date)
        out.date = std::any_of(p.begin(), p.end(), [](const Piece& x) {
            return x.kind == K::Date && (x.text[0] == 'y' || x.text[0] == 'm' || x.text[0] == 'd');
        });
    return out;
}

std::vector<Section> parseFormat(std::string_view code) {
    std::vector<Section> out;
    size_t from = 0;
    for (size_t i = 0; i <= code.size(); ++i) {
        if (i < code.size() && code[i] == '"') {
            i = std::min(code.find('"', i + 1), code.size() - 1);
        } else if (i < code.size() && code[i] == '\\' && i + 1 < code.size()) {
            ++i;
        } else if (i >= code.size() || code[i] == ';') {
            out.push_back(parseSection(code.substr(from, std::min(i, code.size()) - from)));
            from = i + 1;
        }
    }
    return out;
}

std::string generalNumber(double v) {
    if (v == 0) return "0";
    char buf[48];
    const double a = std::fabs(v);
    if (a >= 1e11 || a < 1e-9) {
        std::snprintf(buf, sizeof buf, "%.5E", v);
        // 1.50000E+20 is shown as 1.5E+20
        std::string s = buf;
        const size_t e = s.find('E');
        std::string m = s.substr(0, e);
        while (m.back() == '0') m.pop_back();
        if (m.back() == '.') m.pop_back();
        return m + s.substr(e);
    }
    const int whole = a >= 1 ? static_cast<int>(std::floor(std::log10(a))) + 1 : 1;
    std::snprintf(buf, sizeof buf, "%.*f", std::clamp(10 - whole, 0, 9), v);
    std::string s = buf;
    if (s.find('.') != std::string::npos) {
        while (s.back() == '0') s.pop_back();
        if (s.back() == '.') s.pop_back();
    }
    return s == "-0" ? "0" : s;
}

// Decimal digits of a value of 0 or more, rounded half away from zero as the
// number is written, not as its binary value lies.
std::string fixedDigits(double v, int places) {
    places = std::clamp(places, 0, 30);
    char buf[400];
    const double scaled = v * std::pow(10.0, places);
    if (scaled < 1e15) {
        const double nudged = std::floor(scaled + 0.5 + scaled * 1e-15);
        std::snprintf(buf, sizeof buf, "%.0f", nudged);
        std::string s = buf;
        if (places == 0) return s;
        if (s.size() <= static_cast<size_t>(places)) s.insert(0, static_cast<size_t>(places) + 1 - s.size(), '0');
        s.insert(s.size() - static_cast<size_t>(places), ".");
        return s;
    }
    std::snprintf(buf, sizeof buf, "%.*f", places, v);
    return buf;
}

// `digits` put into digit places from the right; what is over goes in front.
std::string fillWhole(const std::string& places, std::string digits, bool grouped) {
    if (digits == "0" && places.find('0') == std::string::npos) digits.clear();
    std::string out;  // back to front
    int count = 0;
    size_t d = digits.size();
    for (size_t p = places.size(); p > 0 || d > 0;) {
        char c = 0;
        const char place = p > 0 ? places[--p] : '#';
        if (d > 0) c = digits[--d];
        else if (place == '0') c = '0';
        else if (place == '?') c = ' ';
        if (!c) continue;
        if (grouped && c != ' ' && count > 0 && count % 3 == 0) out += ',';
        out += c;
        ++count;
    }
    std::reverse(out.begin(), out.end());
    return out;
}

std::string dateText(const Section& s, double v, bool date1904) {
    using K = Piece::Kind;
    int places = 0;
    bool ampm = false;
    for (const Piece& p : s.pieces) {
        if (p.kind == K::SubSecond) places = static_cast<int>(p.text.size());
        if (p.kind == K::AmPm) ampm = true;
    }
    // Rounded to what is shown before it is taken apart, so 59.9996 s carries.
    const double unit = std::pow(10.0, std::min(places, 3)) * 86400.0;
    v = std::floor(v * unit + 0.5) / unit;
    DateParts d;
    if (!serialToDate(v, date1904, d)) return "########";
    std::string out;
    char buf[64];
    for (const Piece& p : s.pieces) {
        const size_t n = p.text.size();
        const int wide = n >= 2 ? 2 : 1;
        buf[0] = 0;
        switch (p.kind) {
            case K::Literal: out += p.text; break;
            case K::Slash: out += '/'; break;
            case K::Comma: out += ','; break;
            case K::Point: out += '.'; break;
            case K::Percent: out += '%'; break;
            case K::Digit: out += p.text; break;
            case K::Date:
                switch (p.text[0]) {
                    case 'y': std::snprintf(buf, sizeof buf, n > 2 ? "%04d" : "%02d", n > 2 ? d.year : d.year % 100); break;
                    case 'm':
                        if (n <= 2) std::snprintf(buf, sizeof buf, "%0*d", wide, d.month);
                        else if (n == 3) std::snprintf(buf, sizeof buf, "%.3s", kMonths[d.month - 1]);
                        else std::snprintf(buf, sizeof buf, "%.*s", n == 5 ? 1 : 20, kMonths[d.month - 1]);
                        break;
                    case 'd':
                        if (n <= 2) std::snprintf(buf, sizeof buf, "%0*d", wide, d.day);
                        else std::snprintf(buf, sizeof buf, "%.*s", n == 3 ? 3 : 20, kDays[d.weekday]);
                        break;
                    case 'h': {
                        const int h = ampm ? (d.hour % 12 == 0 ? 12 : d.hour % 12) : d.hour;
                        std::snprintf(buf, sizeof buf, "%0*d", wide, h);
                        break;
                    }
                    case 'n': std::snprintf(buf, sizeof buf, "%0*d", wide, d.minute); break;
                    default: std::snprintf(buf, sizeof buf, "%0*d", wide, d.second); break;
                }
                out += buf;
                break;
            case K::Elapsed: {
                const double per = p.text[0] == 'h' ? 24.0 : p.text[0] == 'm' ? 1440.0 : 86400.0;
                std::snprintf(buf, sizeof buf, "%0*.0f", static_cast<int>(std::min<size_t>(n, 20)), std::floor(v * per + 1e-7));
                out += buf;
                break;
            }
            case K::AmPm:
                out += p.text == "A/P" ? (d.hour < 12 ? "A" : "P") : (d.hour < 12 ? "AM" : "PM");
                break;
            case K::SubSecond: {
                const auto part = static_cast<long>(d.fraction * std::pow(10.0, std::min(places, 9)) + 0.5);
                std::snprintf(buf, sizeof buf, ".%0*ld", std::min(places, 9), part);
                out += buf;
                break;
            }
            default: break;
        }
    }
    return out;
}

// The nearest fraction with a denominator of at most `most`.
void nearestFraction(double v, long most, double& num, long& den) {
    double best = 2;
    num = 0;
    den = 1;
    for (long d = 1; d <= most; ++d) {
        const double n = std::floor(v * d + 0.5);
        const double off = std::fabs(v - n / d);
        if (off < best - 1e-12) {
            best = off;
            num = n;
            den = d;
        }
    }
}

std::string fractionText(const Section& s, double v) {
    using K = Piece::Kind;
    const auto& p = s.pieces;
    size_t slash = 0;
    while (p[slash].kind != K::Slash) ++slash;
    const bool whole = std::count_if(p.begin(), p.begin() + static_cast<std::ptrdiff_t>(slash),
                                     [](const Piece& x) { return x.kind == K::Digit; }) > 1;
    double num;   // of a value without its whole part, as large as that is
    long den;
    const double base = whole ? std::floor(v) : 0;
    double left = base;
    // `/8` is eighths, `/??` up to two digits.
    if (slash + 1 < p.size() && p[slash + 1].kind == K::Literal && std::atol(p[slash + 1].text.c_str()) > 0) {
        den = std::atol(p[slash + 1].text.c_str());
        num = std::round((v - base) * static_cast<double>(den));
    } else {
        const size_t places = slash + 1 < p.size() ? p[slash + 1].text.size() : 1;
        nearestFraction(v - base, places >= 3 ? 999 : places == 2 ? 99 : 9, num, den);
    }
    if (whole && num == static_cast<double>(den)) {
        left += 1;
        num = 0;
    }
    std::string out;
    bool first = true;
    for (size_t i = 0; i < p.size(); ++i) {
        if (p[i].kind == K::Literal && i != slash + 1) {
            out += p[i].text;
        } else if (i == slash) {
            out += num != 0 || !whole ? "/" : " ";
        } else if (i == slash + 1) {
            std::string d = num != 0 || !whole ? std::to_string(den) : "";
            if (d.size() < p[i].text.size() && p[i].kind == K::Digit) d.append(p[i].text.size() - d.size(), ' ');
            out += d;
        } else if (p[i].kind == K::Digit) {
            const bool isWhole = whole && first;
            first = false;
            out += isWhole ? fillWhole(p[i].text, left != 0 || num == 0 ? fixedDigits(left, 0) : "0", false)
                           : num != 0 || !whole ? fillWhole(p[i].text, fixedDigits(num, 0), false)
                                           : std::string(p[i].text.size(), ' ');
        }
    }
    return out;
}

std::string numberText(const Section& s, double v) {
    using K = Piece::Kind;
    const auto& p = s.pieces;
    if (std::any_of(p.begin(), p.end(), [](const Piece& x) { return x.kind == K::Slash; }) && s.number) return fractionText(s, v);

    // The places before the point, after it, and in the exponent.
    std::string whole, part, power;
    std::string* into = &whole;
    size_t lastDigit = p.size();
    int commasAfter = 0;
    bool grouped = false, exponent = false;
    int percent = 0;
    for (size_t i = 0; i < p.size(); ++i) {
        switch (p[i].kind) {
            case K::Digit:
                if (commasAfter && into == &whole) grouped = true;
                if (into != &power) commasAfter = 0;
                *into += p[i].text;
                lastDigit = i;
                break;
            case K::Point: into = &part; break;
            case K::Comma:
                if (lastDigit != p.size() && !exponent) ++commasAfter;
                break;
            case K::Percent: ++percent; break;
            case K::Exponent:
                into = &power;
                exponent = true;
                break;
            default: break;
        }
    }
    for (int i = 0; i < percent; ++i) v *= 100;
    for (int i = 0; i < commasAfter; ++i) v /= 1000;  // a comma after the digits scales
    v = std::fmin(v, std::numeric_limits<double>::max());

    int exp = 0;
    if (exponent && v > 1e-300) {
        const int step = std::max<int>(1, static_cast<int>(whole.size()));
        exp = static_cast<int>(std::floor(std::log10(v)));
        exp = static_cast<int>(std::floor(static_cast<double>(exp) / step)) * step;
        v /= std::pow(10.0, exp);
        const std::string round = fixedDigits(v, static_cast<int>(part.size()));
        if (std::strtod(round.c_str(), nullptr) >= std::pow(10.0, step)) {
            v /= std::pow(10.0, step);
            exp += step;
        }
    }
    const std::string digits = fixedDigits(v, static_cast<int>(part.size()));
    const size_t point = digits.find('.');
    std::string fraction = point == std::string::npos ? "" : digits.substr(point + 1);
    // Places that show nothing for a zero at the end.
    for (size_t i = part.size(); i > 0 && i <= fraction.size() && part[i - 1] != '0' && fraction[i - 1] == '0'; --i) {
        if (part[i - 1] == '?') fraction[i - 1] = ' ';
        else fraction.erase(i - 1, 1);
    }

    std::string out;
    bool wroteWhole = false;
    size_t partAt = 0;
    into = &whole;
    // Literals between digits (a phone number's) stay where they are: the last
    // places take their digits, and the first take all that is left.
    std::string wholeText = digits.substr(0, point);
    std::vector<size_t> runs;
    for (size_t i = 0; i < p.size(); ++i) {
        if (p[i].kind == K::Point || p[i].kind == K::Exponent) break;
        if (p[i].kind == K::Digit) runs.push_back(i);
    }
    const bool split = !grouped && runs.size() > 1;
    std::vector<std::string> runText(p.size());
    if (split) {
        std::string rest = wholeText == "0" ? "" : wholeText;
        for (size_t k = runs.size(); k-- > 0;) {
            const std::string& places = p[runs[k]].text;
            const size_t take = k == 0 ? rest.size() : std::min(rest.size(), places.size());
            runText[runs[k]] = fillWhole(places, rest.substr(rest.size() - take), false);
            rest.erase(rest.size() - take);
        }
    }
    for (size_t i = 0; i < p.size(); ++i) {
        switch (p[i].kind) {
            case K::Literal: out += p[i].text; break;
            case K::General: out += generalNumber(v); break;
            case K::Percent: out += '%'; break;
            case K::Point:
                if (!wroteWhole) out += fillWhole(whole, wholeText, grouped);
                wroteWhole = true;
                out += '.';
                into = &part;
                break;
            case K::Exponent: {
                out += p[i].text[0];
                if (exp < 0) out += '-';
                else if (p[i].text[1] == '+') out += '+';
                into = &power;
                break;
            }
            case K::Digit:
                if (into == &whole && split) {
                    out += runText[i];
                    wroteWhole = true;
                } else if (into == &whole) {
                    if (!wroteWhole) out += fillWhole(whole, wholeText, grouped);
                    wroteWhole = true;
                } else if (into == &part) {
                    const size_t n = p[i].text.size();
                    if (partAt < fraction.size()) out += fraction.substr(partAt, n);
                    partAt += n;
                } else {
                    out += fillWhole(p[i].text, std::to_string(std::abs(exp)), false);
                }
                break;
            case K::Comma:
                if (!s.number) out += ',';
                break;
            default: break;
        }
    }
    return out;
}

bool meets(const Section& s, double v) {
    const std::string_view c = s.compare;
    if (c == "<") return v < s.bound;
    if (c == "<=") return v <= s.bound;
    if (c == ">") return v > s.bound;
    if (c == ">=") return v >= s.bound;
    if (c == "<>") return v != s.bound;
    return v == s.bound;
}

}  // namespace

double dateToSerial(int64_t year, int64_t month, int64_t day, bool date1904) {
    // Months past the year's end or before its start are the next's and the last's.
    const int64_t m = month - 1;
    const int64_t shift = m >= 0 ? m / 12 : -((11 - m) / 12);
    const int64_t days = daysFromCivil(year + shift, m - shift * 12 + 1, 1) + day - 1;
    if (date1904) return static_cast<double>(days - kEpoch1904);
    // Serial 60 is 29 February 1900, a day there never was.
    const int64_t serial = days - kEpoch1900;
    return static_cast<double>(serial >= 60 ? serial + 1 : serial);
}

bool serialToDate(double serial, bool date1904, DateParts& out) {
    if (!(serial >= 0) || serial >= 2958466) return false;
    double day = std::floor(serial);
    // Rounded to the microsecond a serial holds, so 12:00 is not 11:59:59.
    double seconds = std::floor((serial - day) * 86400e6 + 0.5) / 1e6;
    if (seconds >= 86400) {
        seconds -= 86400;
        ++day;
    }
    const auto n = static_cast<int64_t>(day);
    out = {};
    if (date1904) {
        civilFromDays(n + kEpoch1904, out.year, out.month, out.day);
        out.weekday = static_cast<int>((n + 5) % 7);
    } else {
        if (n == 60) {
            out.year = 1900;
            out.month = 2;
            out.day = 29;
        } else if (n == 0) {
            out.year = 1900;
            out.month = 1;
            out.day = 0;
        } else {
            civilFromDays((n > 60 ? n - 1 : n) + kEpoch1900, out.year, out.month, out.day);
        }
        out.weekday = static_cast<int>((n + 6) % 7);
    }
    const auto whole = static_cast<int>(seconds);
    out.hour = whole / 3600;
    out.minute = whole / 60 % 60;
    out.second = whole % 60;
    out.fraction = seconds - whole;
    return true;
}

std::string formatNumber(double v, std::string_view code, bool date1904) {
    if (code.empty() || !std::isfinite(v)) return generalNumber(v);
    const std::vector<Section> sections = parseFormat(code);
    const Section* use = &sections[0];
    bool minus = v < 0;
    const size_t numeric = sections.size() > 3 ? 3 : sections.size();
    if (sections[0].conditional || (sections.size() > 1 && sections[1].conditional)) {
        use = nullptr;
        for (size_t i = 0; i < numeric && !use; ++i)
            if (!sections[i].conditional || meets(sections[i], v)) use = &sections[i];
        if (!use) return "########";
    } else if (v < 0 && numeric > 1) {
        use = &sections[1];
        minus = false;  // the section says how a negative looks
    } else if (v == 0 && numeric > 2) {
        use = &sections[2];
    }
    if (use->pieces.empty()) return {};
    if (use->date || use->time) return v < 0 ? "########" : dateText(*use, v, date1904);
    if (use->text && !use->number) return generalNumber(v);
    std::string s = numberText(*use, std::fabs(v));
    // Nothing is left of a small negative once rounded: no sign either.
    if (minus && std::any_of(s.begin(), s.end(), [](char c) { return c >= '1' && c <= '9'; })) s.insert(0, "-");
    return s;
}

std::string formatText(std::string_view text, std::string_view code) {
    const std::vector<Section> sections = parseFormat(code);
    const Section* use = sections.size() > 3 ? &sections[3] : sections.back().text ? &sections.back() : nullptr;
    if (!use) return std::string(text);
    std::string out;
    for (const Piece& p : use->pieces) {
        if (p.kind == Piece::Kind::Text) out += text;
        else if (p.kind == Piece::Kind::Literal) out += p.text;
    }
    return out;
}

int formatDateKind(std::string_view code) {
    if (code.empty()) return 0;
    const Section s = parseFormat(code)[0];
    return s.date ? 1 : s.time ? 2 : 0;
}

}  // namespace bro::office
