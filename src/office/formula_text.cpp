// The functions of text and of dates.

#include "office/calc.h"

#include <algorithm>

namespace bro::office {

namespace {

using Args = std::span<Operand>;

constexpr size_t kMaxText = 32767;

// Characters are code points; these are places in bytes.
bool isLead(char c) { return (static_cast<uint8_t>(c) & 0xC0) != 0x80; }
size_t length(std::string_view s) { return static_cast<size_t>(std::count_if(s.begin(), s.end(), isLead)); }
size_t skip(std::string_view s, size_t from, double chars) {
    while (from < s.size() && chars >= 1) {
        for (++from; from < s.size() && !isLead(s[from]);) ++from;
        --chars;
    }
    return from;
}

std::string encode(uint32_t cp) {
    std::string out;
    if (cp < 0x80) {
        out += static_cast<char>(cp);
    } else if (cp < 0x800) {
        out += static_cast<char>(0xC0u | (cp >> 6));
        out += static_cast<char>(0x80u | (cp & 0x3Fu));
    } else if (cp < 0x10000) {
        out += static_cast<char>(0xE0u | (cp >> 12));
        out += static_cast<char>(0x80u | ((cp >> 6) & 0x3Fu));
        out += static_cast<char>(0x80u | (cp & 0x3Fu));
    } else {
        out += static_cast<char>(0xF0u | (cp >> 18));
        out += static_cast<char>(0x80u | ((cp >> 12) & 0x3Fu));
        out += static_cast<char>(0x80u | ((cp >> 6) & 0x3Fu));
        out += static_cast<char>(0x80u | (cp & 0x3Fu));
    }
    return out;
}

uint32_t firstCodePoint(std::string_view s) {
    const auto b = [&](size_t i) { return i < s.size() ? static_cast<uint8_t>(s[i]) : 0u; };
    if (b(0) < 0x80) return b(0);
    if (b(0) < 0xE0) return ((b(0) & 0x1F) << 6) | (b(1) & 0x3F);
    if (b(0) < 0xF0) return ((b(0) & 0x0F) << 12) | ((b(1) & 0x3F) << 6) | (b(2) & 0x3F);
    return ((b(0) & 0x07) << 18) | ((b(1) & 0x3F) << 12) | ((b(2) & 0x3F) << 6) | (b(3) & 0x3F);
}

// The other way from foldCase, over the same letters.
std::string upperCase(std::string_view s) {
    std::string out(s);
    for (size_t i = 0; i < out.size(); ++i) {
        const auto b = static_cast<uint8_t>(out[i]);
        if (b >= 'a' && b <= 'z') {
            out[i] = static_cast<char>(b - 32);
        } else if ((b & 0xE0) == 0xC0 && i + 1 < out.size()) {
            uint32_t cp = (uint32_t{b & 0x1Fu} << 6) | (static_cast<uint8_t>(out[i + 1]) & 0x3Fu);
            if ((cp >= 0xE0 && cp <= 0xFE && cp != 0xF7) || (cp >= 0x3B1 && cp <= 0x3C9 && cp != 0x3C2) || (cp >= 0x430 && cp <= 0x44F))
                cp -= 32;
            else if (cp >= 0x450 && cp <= 0x45F)
                cp -= 80;
            out[i] = static_cast<char>(0xC0u | (cp >> 6));
            out[i + 1] = static_cast<char>(0x80u | (cp & 0x3Fu));
            ++i;
        }
    }
    return out;
}

std::string properCase(std::string_view s) {
    const std::string low = foldCase(s);
    std::string out;
    bool start = true;
    for (size_t i = 0; i < low.size();) {
        const size_t end = skip(low, i, 1);
        const std::string_view ch(low.data() + i, end - i);
        const bool letter = ch.size() > 1 || (ch[0] >= 'a' && ch[0] <= 'z');
        out += letter && start ? upperCase(ch) : std::string(ch);
        start = !letter;
        i = end;
    }
    return out;
}

Operand text(std::string s) {
    if (s.size() > kMaxText && length(s) > kMaxText) return CellError::Value;
    return Scalar::text(std::move(s));
}

template <bool AnyCase>
Operand find(Calc&, Args a) {
    std::string what = textArg(a, 0), in = textArg(a, 1);
    const double start = numArg(a, 2, 1);
    if (start < 1 || start > static_cast<double>(length(in)) + 1) return CellError::Value;
    const size_t from = skip(in, 0, start - 1);
    if (AnyCase) {
        what = foldCase(what);
        in = foldCase(in);
    }
    if (AnyCase && what.find_first_of("*?~") != std::string::npos) {
        for (size_t p = from; p <= in.size(); p = p < in.size() ? skip(in, p, 1) : p + 1)
            if (wildcardMatch(what + "*", std::string_view(in).substr(p)))
                return static_cast<double>(length(std::string_view(in).substr(0, p))) + 1;
        return CellError::Value;
    }
    const size_t at = in.find(what, from);
    if (at == std::string::npos) return CellError::Value;
    return static_cast<double>(length(std::string_view(in).substr(0, at))) + 1;
}

// Every text of the arguments in reading order.
Scalar pieces(Calc& calc, Args args, bool blanks, std::vector<std::string>& out) {
    Scalar bad;
    for (const Operand& a : args) {
        if (!blanks) {
            calc.each(a, [&](const Item& i) {
                if (i.kind == CellKind::Error) bad = scalarOf(i);
                else out.push_back(toText(scalarOf(i)));
                return !bad.isError();
            });
        } else {
            const auto g = calc.grid(a);
            for (const Scalar& s : g->cells) {
                if (s.isError()) return s;
                out.push_back(toText(s));
            }
        }
        if (bad.isError()) return bad;
    }
    return bad;
}

Operand concat(Calc& calc, Args a) {
    std::vector<std::string> parts;
    if (const Scalar bad = pieces(calc, a, false, parts); bad.isError()) return bad;
    std::string out;
    for (const std::string& p : parts) out += p;
    return text(std::move(out));
}

Operand textJoin(Calc& calc, Args a) {
    const std::string between = textArg(a, 0);
    const bool skipEmpty = !given(a, 1) || numArg(a, 1) != 0;
    std::vector<std::string> parts;
    if (const Scalar bad = pieces(calc, a.subspan(2), !skipEmpty, parts); bad.isError()) return bad;
    std::string out;
    bool first = true;
    for (const std::string& p : parts) {
        if (skipEmpty && p.empty()) continue;
        if (!first) out += between;
        first = false;
        out += p;
        if (out.size() > kMaxText * 4) return CellError::Value;
    }
    return text(std::move(out));
}

Operand substitute(Calc&, Args a) {
    const std::string s = textArg(a, 0), from = textArg(a, 1), to = textArg(a, 2);
    const double which = numArg(a, 3, 0);
    if (given(a, 3) && which < 1) return CellError::Value;
    if (from.empty()) return text(s);
    std::string out;
    size_t done = 0;
    double n = 0;
    for (size_t p = s.find(from); p != std::string::npos; p = s.find(from, p + from.size())) {
        if (which >= 1 && ++n != std::trunc(which)) continue;
        out.append(s, done, p - done);
        out += to;
        done = p + from.size();
        if (out.size() > kMaxText * 4) return CellError::Value;
    }
    out.append(s, done);
    return text(std::move(out));
}

// TEXTBEFORE and TEXTAFTER(text, delimiter, instance, match mode, match end, if not found)
template <bool After>
Operand beside(Calc&, Args a) {
    const std::string s = textArg(a, 0);
    std::string in = s, mark = textArg(a, 1);
    if (numArg(a, 3) != 0) {
        in = foldCase(in);
        mark = foldCase(mark);
    }
    double n = std::trunc(numArg(a, 2, 1));
    if (n == 0) return CellError::Value;
    if (mark.empty()) return text(After == (n > 0) ? s : std::string());
    std::vector<size_t> at;
    for (size_t p = in.find(mark); p != std::string::npos; p = in.find(mark, p + mark.size())) at.push_back(p);
    if (n < 0) n += static_cast<double>(at.size()) + 1;
    if (n >= 1 && n <= static_cast<double>(at.size())) {
        const size_t p = at[static_cast<size_t>(n) - 1];
        return text(After ? s.substr(p + mark.size()) : s.substr(0, p));
    }
    if (numArg(a, 4) != 0) return text(After ? std::string() : s);
    if (given(a, 5)) return a[5];
    return CellError::NA;
}

Operand textSplit(Calc&, Args a) {
    const std::string s = textArg(a, 0), across = textArg(a, 1), down = textArg(a, 2);
    if (across.empty() && down.empty()) return CellError::Value;
    const bool skipEmpty = numArg(a, 3) != 0;
    const auto cut = [&](const std::string& in, const std::string& mark) {
        std::vector<std::string> out;
        size_t from = 0;
        for (;;) {
            const size_t p = mark.empty() ? std::string::npos : in.find(mark, from);
            std::string part = in.substr(from, p == std::string::npos ? p : p - from);
            if (!skipEmpty || !part.empty()) out.push_back(std::move(part));
            if (p == std::string::npos) return out;
            from = p + mark.size();
        }
    };
    std::vector<std::vector<std::string>> rows;
    size_t cols = 0;
    for (const std::string& line : cut(s, down)) {
        rows.push_back(cut(line, across));
        cols = std::max(cols, rows.back().size());
    }
    if (rows.empty() || cols == 0) return CellError::Calc;
    Grid g(static_cast<uint32_t>(rows.size()), static_cast<uint32_t>(cols));
    for (uint32_t r = 0; r < g.rows; ++r)
        for (uint32_t c = 0; c < g.cols; ++c)
            g.at(r, c) = c < rows[r].size() ? Scalar::text(rows[r][c]) : Scalar::error(CellError::NA);
    return g;
}

// ---- dates ---------------------------------------------------------------------

bool parts(Calc& c, double serial, DateParts& out) { return serialToDate(serial, c.book.date1904, out); }

Operand checked(double serial) {
    if (serial < 0 || serial >= 2958466) return CellError::Num;
    return serial;
}

template <typename F>
Operand ofDate(Calc& c, Args a, F f) {
    DateParts d;
    if (!parts(c, numArg(a, 0), d)) return CellError::Num;
    return static_cast<double>(f(d));
}

int daysIn(int year, int month) {
    return static_cast<int>(dateToSerial(year, month + 1, 1, true) - dateToSerial(year, month, 1, true));
}

double isoWeek(double serial, bool date1904) {
    DateParts d;
    serialToDate(serial, date1904, d);
    const double thursday = std::floor(serial) + 4 - (d.weekday == 0 ? 7 : d.weekday);
    DateParts t;
    if (!serialToDate(thursday, date1904, t)) return 52;
    return std::floor((thursday - dateToSerial(t.year, 1, 1, date1904)) / 7) + 1;
}

// Months on, on the same day or the month's last.
Operand monthsOn(Calc& c, Args a, bool end) {
    DateParts d;
    if (!parts(c, numArg(a, 0), d)) return CellError::Num;
    const double months = std::trunc(numArg(a, 1));
    if (std::fabs(months) > 120000) return CellError::Num;
    const auto m = d.month + static_cast<int64_t>(months);
    const bool y4 = c.book.date1904;
    if (end) return checked(dateToSerial(d.year, m + 1, 1, y4) - 1);
    return checked(std::min(dateToSerial(d.year, m, d.day, y4), dateToSerial(d.year, m + 1, 1, y4) - 1));
}

double days360(const DateParts& a, const DateParts& b, bool european) {
    int d0 = a.day, d1 = b.day;
    if (european) {
        d0 = std::min(d0, 30);
        d1 = std::min(d1, 30);
    } else {
        if (a.month == 2 && a.day == daysIn(a.year, 2)) d0 = 30;
        d0 = std::min(d0, 30);
        if (d1 == 31 && d0 == 30) d1 = 30;
    }
    return (b.year - a.year) * 360.0 + (b.month - a.month) * 30.0 + (d1 - d0);
}

Operand dateDif(Calc& c, Args a) {
    const double from = std::floor(numArg(a, 0)), to = std::floor(numArg(a, 1));
    const std::string unit = foldCase(textArg(a, 2));
    DateParts x, y;
    if (from > to || !parts(c, from, x) || !parts(c, to, y)) return CellError::Num;
    const int months = (y.year - x.year) * 12 + y.month - x.month - (y.day < x.day ? 1 : 0);
    if (unit == "d") return to - from;
    if (unit == "m") return static_cast<double>(months);
    if (unit == "y") return static_cast<double>(months / 12);
    if (unit == "ym") return static_cast<double>(months % 12);
    const bool y4 = c.book.date1904;
    if (unit == "md") return to - dateToSerial(y.year, y.day < x.day ? y.month - 1 : y.month, x.day, y4);
    if (unit == "yd") {
        double back = dateToSerial(y.year, x.month, x.day, y4);
        if (back > to) back = dateToSerial(y.year - 1, x.month, x.day, y4);
        return to - back;
    }
    return CellError::Num;
}

Operand yearFrac(Calc& c, Args a) {
    double from = std::floor(numArg(a, 0)), to = std::floor(numArg(a, 1));
    if (from > to) std::swap(from, to);
    DateParts x, y;
    if (!parts(c, from, x) || !parts(c, to, y)) return CellError::Num;
    switch (static_cast<int>(std::clamp(numArg(a, 2), -1.0, 9.0))) {
        case 0: return days360(x, y, false) / 360;
        case 1: {
            double days = 0;
            for (int yr = x.year; yr <= y.year; ++yr) days += daysIn(yr, 2) + 337;
            return (to - from) / (days / (y.year - x.year + 1));
        }
        case 2: return (to - from) / 360;
        case 3: return (to - from) / 365;
        case 4: return days360(x, y, true) / 360;
        default: return CellError::Num;
    }
}

std::vector<double> holidays(Calc& c, Args a, size_t i) {
    std::vector<double> out;
    if (i < a.size()) c.each(a[i], [&](const Item& it) {
        if (it.kind == CellKind::Number) out.push_back(std::floor(it.num));
        return true;
    });
    std::sort(out.begin(), out.end());
    out.erase(std::unique(out.begin(), out.end()), out.end());
    return out;
}

// Which days (0 Sunday) are free, from WORKDAY.INTL's number or its seven digits.
bool weekend(const Scalar& s, bool (&off)[7]) {
    std::fill(std::begin(off), std::end(off), false);
    if (s.kind == CellKind::String) {
        if (s.str.size() != 7 || s.str.find_first_not_of("01") != std::string::npos || s.str == "1111111") return false;
        for (size_t i = 0; i < 7; ++i) off[(i + 1) % 7] = s.str[i] == '1';  // Monday first
        return true;
    }
    const int n = s.kind == CellKind::Empty ? 1 : static_cast<int>(s.num);
    if (n >= 1 && n <= 7) {
        off[(n + 5) % 7] = true;
        off[(n + 6) % 7] = true;
    } else if (n >= 11 && n <= 17) {
        off[n - 11] = true;
    } else {
        return false;
    }
    return true;
}

Operand workdays(Calc& c, Args a, const Scalar& free, size_t holidayArg) {
    double from = std::floor(numArg(a, 0)), to = std::floor(numArg(a, 1));
    bool off[7];
    DateParts d;
    if (!weekend(free, off) || !parts(c, from, d) || !parts(c, to, d)) return CellError::Num;
    const double sign = from > to ? -1 : 1;
    if (from > to) std::swap(from, to);
    parts(c, from, d);
    const auto isOff = [&](double day) { return off[static_cast<size_t>(std::fmod(d.weekday + day - from, 7))]; };
    double n = 0;
    const double weeks = std::floor((to - from + 1) / 7);
    n += weeks * static_cast<double>(std::count(std::begin(off), std::end(off), false));
    for (double day = from + weeks * 7; day <= to; ++day) n += isOff(day) ? 0 : 1;
    for (const double h : holidays(c, a, holidayArg))
        if (h >= from && h <= to && !isOff(h)) --n;
    return n * sign;
}

Operand workday(Calc& c, Args a, const Scalar& free, size_t holidayArg) {
    double day = std::floor(numArg(a, 0)), left = std::trunc(numArg(a, 1));
    bool off[7];
    DateParts d;
    if (!weekend(free, off) || !parts(c, day, d) || std::fabs(left) > 3e6) return CellError::Num;
    const auto free7 = holidays(c, a, holidayArg);
    const int step = left < 0 ? -1 : 1;
    int week = d.weekday;
    for (left = std::fabs(left); left > 0;) {
        day += step;
        week = (week + step + 7) % 7;
        if (day < 0) return CellError::Num;
        if (!off[week] && !std::binary_search(free7.begin(), free7.end(), day)) --left;
    }
    return checked(day);
}

Operand fixed(double v, double places, bool commas, const char* before) {
    const int n = static_cast<int>(std::clamp(places, -15.0, 30.0));
    const double unit = std::pow(10.0, -n);
    if (n < 0) v = std::round(v / unit) * unit;
    const std::string code = std::string(commas ? "#,##0" : "0") + (n > 0 ? "." + std::string(static_cast<size_t>(n), '0') : "");
    const std::string s = formatNumber(std::fabs(v), code, false);
    const bool minus = v < 0 && s.find_first_of("123456789") != std::string::npos;
    if (!*before) return Scalar::text((minus ? "-" : "") + s);
    return Scalar::text(minus ? "(" + std::string(before) + s + ")" : before + s);
}

const FunctionEntry kTextDate[] = {
    {"LEN", {"t", 1, 1, false}, [](Calc&, Args a) -> Operand { return static_cast<double>(length(textArg(a, 0))); }},
    {"LEFT", {"tn", 1, 2, false}, [](Calc&, Args a) -> Operand {
         const std::string s = textArg(a, 0);
         if (numArg(a, 1, 1) < 0) return CellError::Value;
         return Scalar::text(s.substr(0, skip(s, 0, numArg(a, 1, 1))));
     }},
    {"RIGHT", {"tn", 1, 2, false}, [](Calc&, Args a) -> Operand {
         const std::string s = textArg(a, 0);
         const double n = std::trunc(numArg(a, 1, 1));
         if (n < 0) return CellError::Value;
         return Scalar::text(s.substr(skip(s, 0, std::max(0.0, static_cast<double>(length(s)) - n))));
     }},
    {"MID", {"tnn", 3, 3, false}, [](Calc&, Args a) -> Operand {
         const std::string s = textArg(a, 0);
         if (numArg(a, 1) < 1 || numArg(a, 2) < 0) return CellError::Value;
         const size_t from = skip(s, 0, std::trunc(numArg(a, 1)) - 1);
         return Scalar::text(s.substr(from, skip(s, from, numArg(a, 2)) - from));
     }},
    {"UPPER", {"t", 1, 1, false}, [](Calc&, Args a) -> Operand { return Scalar::text(upperCase(textArg(a, 0))); }},
    {"LOWER", {"t", 1, 1, false}, [](Calc&, Args a) -> Operand { return Scalar::text(foldCase(textArg(a, 0))); }},
    {"PROPER", {"t", 1, 1, false}, [](Calc&, Args a) -> Operand { return Scalar::text(properCase(textArg(a, 0))); }},
    {"TRIM", {"t", 1, 1, false}, [](Calc&, Args a) -> Operand {
         std::string out;
         for (const char c : textArg(a, 0))
             if (c != ' ' || (!out.empty() && out.back() != ' ')) out += c;
         if (!out.empty() && out.back() == ' ') out.pop_back();
         return Scalar::text(std::move(out));
     }},
    {"CLEAN", {"t", 1, 1, false}, [](Calc&, Args a) -> Operand {
         std::string s = textArg(a, 0);
         std::erase_if(s, [](char c) { return static_cast<uint8_t>(c) < 0x20; });
         return Scalar::text(std::move(s));
     }},
    {"CONCAT", {"r", 1, 255, false}, concat},
    {"CONCATENATE", {"t", 1, 255, false}, concat},
    {"TEXTJOIN", {"tbr", 3, 255, false}, textJoin},
    {"TEXTBEFORE", {"ttnnns", 2, 6, false}, beside<false>},
    {"TEXTAFTER", {"ttnnns", 2, 6, false}, beside<true>},
    {"TEXTSPLIT", {"tttn", 2, 4, true}, textSplit},
    {"SUBSTITUTE", {"tttn", 3, 4, false}, substitute},
    {"REPLACE", {"tnnt", 4, 4, false}, [](Calc&, Args a) -> Operand {
         const std::string s = textArg(a, 0);
         if (numArg(a, 1) < 1 || numArg(a, 2) < 0) return CellError::Value;
         const size_t from = skip(s, 0, std::trunc(numArg(a, 1)) - 1), to = skip(s, from, numArg(a, 2));
         return text(s.substr(0, from) + textArg(a, 3) + s.substr(to));
     }},
    {"FIND", {"ttn", 2, 3, false}, find<false>},
    {"SEARCH", {"ttn", 2, 3, false}, find<true>},
    {"REPT", {"tn", 2, 2, false}, [](Calc&, Args a) -> Operand {
         const std::string s = textArg(a, 0);
         const double n = std::trunc(numArg(a, 1));
         if (n < 0 || n * static_cast<double>(s.size()) > static_cast<double>(kMaxText)) return CellError::Value;
         std::string out;
         for (double i = 0; i < n && !s.empty(); ++i) out += s;
         return Scalar::text(std::move(out));
     }},
    {"EXACT", {"tt", 2, 2, false}, [](Calc&, Args a) -> Operand { return Scalar::boolean(textArg(a, 0) == textArg(a, 1)); }},
    {"CHAR", {"n", 1, 1, false}, [](Calc&, Args a) -> Operand {
         const double n = std::trunc(numArg(a, 0));
         if (n < 1 || n > 255) return CellError::Value;
         return Scalar::text(encode(static_cast<uint32_t>(n)));
     }},
    {"UNICHAR", {"n", 1, 1, false}, [](Calc&, Args a) -> Operand {
         const double n = std::trunc(numArg(a, 0));
         if (n < 1 || n > 0x10FFFF || (n >= 0xD800 && n < 0xE000)) return CellError::Value;
         return Scalar::text(encode(static_cast<uint32_t>(n)));
     }},
    {"CODE", {"t", 1, 1, false}, [](Calc&, Args a) -> Operand {
         const std::string s = textArg(a, 0);
         if (s.empty()) return CellError::Value;
         return static_cast<double>(firstCodePoint(s));
     }},
    {"UNICODE", {"t", 1, 1, false}, [](Calc&, Args a) -> Operand {
         const std::string s = textArg(a, 0);
         if (s.empty()) return CellError::Value;
         return static_cast<double>(firstCodePoint(s));
     }},
    {"T", {"e", 1, 1, false}, [](Calc&, Args a) -> Operand {
         if (a[0].one.kind == CellKind::String || a[0].one.isError()) return a[0];
         return Scalar::text({});
     }},
    {"VALUE", {"n", 1, 1, false}, [](Calc&, Args a) -> Operand { return numArg(a, 0); }},
    {"NUMBERVALUE", {"ttt", 1, 3, false}, [](Calc&, Args a) -> Operand {
         const std::string point = textArg(a, 1, "."), group = textArg(a, 2, ",");
         std::string out;
         for (const char c : textArg(a, 0)) {
             if (c == ' ' || (!group.empty() && c == group[0])) continue;
             out += !point.empty() && c == point[0] ? '.' : c;
         }
         double v = 0;
         if (!out.empty() && !textToNumber(out, false, v)) return CellError::Value;
         return v;
     }},
    {"TEXT", {"st", 2, 2, false}, [](Calc& c, Args a) -> Operand {
         const Scalar& s = a[0].one;
         const std::string code = textArg(a, 1);
         if (s.kind == CellKind::Bool) return Scalar::text(toText(s));
         double v = s.num;
         if (s.kind == CellKind::String && !textToNumber(s.str, c.book.date1904, v)) return Scalar::text(formatText(s.str, code));
         return Scalar::text(code.empty() ? std::string() : formatNumber(v, code, c.book.date1904));
     }},
    {"FIXED", {"nnb", 1, 3, false}, [](Calc&, Args a) -> Operand { return fixed(numArg(a, 0), numArg(a, 1, 2), numArg(a, 2) == 0, ""); }},
    {"DOLLAR", {"nn", 1, 2, false}, [](Calc&, Args a) -> Operand { return fixed(numArg(a, 0), numArg(a, 1, 2), true, "$"); }},
    {"HYPERLINK", {"ts", 1, 2, false}, [](Calc&, Args a) -> Operand { return given(a, 1) ? a[1] : a[0]; }},

    {"DATE", {"nnn", 3, 3, false}, [](Calc& c, Args a) -> Operand {
         double y = std::trunc(numArg(a, 0));
         const double m = std::trunc(numArg(a, 1)), d = std::trunc(numArg(a, 2));
         if (y < 0 || y > 9999 || std::fabs(m) > 1e6 || std::fabs(d) > 1e7) return CellError::Num;
         if (y < 1900) y += 1900;
         return checked(dateToSerial(static_cast<int64_t>(y), static_cast<int64_t>(m), static_cast<int64_t>(d), c.book.date1904));
     }},
    {"TIME", {"nnn", 3, 3, false}, [](Calc&, Args a) -> Operand {
         const double s = std::trunc(numArg(a, 0)) * 3600 + std::trunc(numArg(a, 1)) * 60 + std::trunc(numArg(a, 2));
         if (s < 0) return CellError::Num;
         return std::fmod(s, 86400) / 86400;
     }},
    {"DATEVALUE", {"t", 1, 1, false}, [](Calc& c, Args a) -> Operand {
         double v = 0;
         const std::string s = textArg(a, 0);
         if (s.find_first_of("-/") == std::string::npos || !textToNumber(s, c.book.date1904, v)) return CellError::Value;
         return std::floor(v);
     }},
    {"TIMEVALUE", {"t", 1, 1, false}, [](Calc& c, Args a) -> Operand {
         double v = 0;
         const std::string s = textArg(a, 0);
         if (s.find(':') == std::string::npos || !textToNumber(s, c.book.date1904, v)) return CellError::Value;
         return v - std::floor(v);
     }},
    {"TODAY", {"", 0, 0, false}, [](Calc& c, Args) -> Operand { return std::floor(c.now); }},
    {"NOW", {"", 0, 0, false}, [](Calc& c, Args) -> Operand { return c.now; }},
    {"YEAR", {"n", 1, 1, false}, [](Calc& c, Args a) { return ofDate(c, a, [](const DateParts& d) { return d.year; }); }},
    {"MONTH", {"n", 1, 1, false}, [](Calc& c, Args a) { return ofDate(c, a, [](const DateParts& d) { return d.month; }); }},
    {"DAY", {"n", 1, 1, false}, [](Calc& c, Args a) { return ofDate(c, a, [](const DateParts& d) { return d.day; }); }},
    {"HOUR", {"n", 1, 1, false}, [](Calc& c, Args a) { return ofDate(c, a, [](const DateParts& d) { return d.hour; }); }},
    {"MINUTE", {"n", 1, 1, false}, [](Calc& c, Args a) { return ofDate(c, a, [](const DateParts& d) { return d.minute; }); }},
    {"SECOND", {"n", 1, 1, false}, [](Calc& c, Args a) { return ofDate(c, a, [](const DateParts& d) { return d.second; }); }},
    {"WEEKDAY", {"nn", 1, 2, false}, [](Calc& c, Args a) -> Operand {
         DateParts d;
         if (!parts(c, numArg(a, 0), d)) return CellError::Num;
         const int how = static_cast<int>(numArg(a, 1, 1));
         if (how == 1) return d.weekday + 1.0;
         if (how == 2) return (d.weekday + 6) % 7 + 1.0;
         if (how == 3) return (d.weekday + 6) % 7 + 0.0;
         if (how >= 11 && how <= 17) return (d.weekday - (how - 10) % 7 + 7) % 7 + 1.0;
         return CellError::Num;
     }},
    {"WEEKNUM", {"nn", 1, 2, false}, [](Calc& c, Args a) -> Operand {
         DateParts d;
         if (!parts(c, numArg(a, 0), d)) return CellError::Num;
         const int how = static_cast<int>(numArg(a, 1, 1));
         if (how == 21) return isoWeek(numArg(a, 0), c.book.date1904);
         const int first = how == 1 ? 0 : how == 2 ? 1 : how >= 11 && how <= 17 ? (how - 10) % 7 : -1;
         if (first < 0) return CellError::Num;
         const double jan1 = dateToSerial(d.year, 1, 1, c.book.date1904);
         DateParts j;
         parts(c, jan1, j);
         return std::floor((std::floor(numArg(a, 0)) - jan1 + (j.weekday - first + 7) % 7) / 7) + 1;
     }},
    {"ISOWEEKNUM", {"n", 1, 1, false}, [](Calc& c, Args a) -> Operand {
         DateParts d;
         if (!parts(c, numArg(a, 0), d)) return CellError::Num;
         return isoWeek(numArg(a, 0), c.book.date1904);
     }},
    {"EDATE", {"nn", 2, 2, false}, [](Calc& c, Args a) -> Operand { return monthsOn(c, a, false); }},
    {"EOMONTH", {"nn", 2, 2, false}, [](Calc& c, Args a) -> Operand { return monthsOn(c, a, true); }},
    {"DAYS", {"nn", 2, 2, false}, [](Calc&, Args a) -> Operand { return std::floor(numArg(a, 0)) - std::floor(numArg(a, 1)); }},
    {"DAYS360", {"nnb", 2, 3, false}, [](Calc& c, Args a) -> Operand {
         DateParts x, y;
         if (!parts(c, numArg(a, 0), x) || !parts(c, numArg(a, 1), y)) return CellError::Num;
         return days360(x, y, numArg(a, 2) != 0);
     }},
    {"DATEDIF", {"nnt", 3, 3, false}, dateDif},
    {"YEARFRAC", {"nnn", 2, 3, false}, yearFrac},
    {"NETWORKDAYS", {"nnr", 2, 3, false}, [](Calc& c, Args a) -> Operand { return workdays(c, a, {}, 2); }},
    {"NETWORKDAYS.INTL", {"nnsr", 2, 4, false}, [](Calc& c, Args a) -> Operand {
         return workdays(c, a, given(a, 2) ? a[2].one : Scalar{}, 3);
     }},
    {"WORKDAY", {"nnr", 2, 3, false}, [](Calc& c, Args a) -> Operand { return workday(c, a, {}, 2); }},
    {"WORKDAY.INTL", {"nnsr", 2, 4, false}, [](Calc& c, Args a) -> Operand {
         return workday(c, a, given(a, 2) ? a[2].one : Scalar{}, 3);
     }},
};

}  // namespace

std::span<const FunctionEntry> textDateFunctions() { return kTextDate; }

}  // namespace bro::office
