#include "layout/typed_date.h"

#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <optional>
#include <string_view>
#include <vector>

namespace bro::layout {

namespace {

std::atomic<bool> s_monthFirst{true};

// The text's runs of digits and of letters; what stands between them only
// parts them.
struct Run {
    std::string text;   // letters in lower case
    bool number = false;
    int value = 0;      // of a number of at most 8 digits
    size_t size() const { return text.size(); }
};

bool runsOf(std::string_view text, std::vector<Run>& out) {
    for (size_t i = 0; i < text.size();) {
        const auto kind = [&](size_t at) {
            const char c = text[at];
            return c >= '0' && c <= '9' ? 1 : (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ? 2 : 0;
        };
        const int k = kind(i);
        if (k == 0) {
            if (std::string_view(" -/.,:").find(text[i]) == std::string_view::npos) return false;
            ++i;
            continue;
        }
        Run r;
        r.number = k == 1;
        for (; i < text.size() && kind(i) == k; ++i)
            r.text += text[i] >= 'A' && text[i] <= 'Z' ? static_cast<char>(text[i] - 'A' + 'a') : text[i];
        if (r.number) {
            if (r.size() > 8) return false;
            r.value = std::atoi(r.text.c_str());
        }
        out.push_back(std::move(r));
    }
    return !out.empty();
}

// 1 to 12 for a month's English name, or three letters of it and more.
int monthNamed(const std::string& word) {
    static constexpr std::string_view kNames[] = {"january", "february", "march", "april", "may", "june", "july",
                                                  "august", "september", "october", "november", "december"};
    if (word.size() < 3) return 0;
    for (int i = 0; i < 12; ++i)
        if (kNames[i].substr(0, word.size()) == word) return i + 1;
    return word == "sept" ? 9 : 0;
}

std::string padded(int v, int places) {
    char out[16];
    std::snprintf(out, sizeof out, "%0*d", places, v);
    return out;
}

// A year of four digits, or of two: 30 is 2030 and 85 is 1985.
std::optional<int> yearOf(const Run& r) {
    if (!r.number) return std::nullopt;
    if (r.size() == 4) return r.value;
    if (r.size() == 2) return r.value < 70 ? 2000 + r.value : 1900 + r.value;
    return std::nullopt;
}

std::string dateText(int y, int m, int d) {
    std::string v = padded(y, 4) + "-" + padded(m, 2) + "-" + padded(d, 2);
    return std::isnan(parseControlValue(ValueKind::Date, v)) ? std::string() : v;
}

// Two numbers and which of them is the month: the one that can be, else as
// the viewer writes it.
std::string dayAndMonth(int year, int a, int b) {
    const bool monthFirst = a > 12 ? false : b > 12 ? true : s_monthFirst.load(std::memory_order_relaxed);
    return monthFirst ? dateText(year, a, b) : dateText(year, b, a);
}

std::string typedDay(std::string_view text) {
    std::vector<Run> r;
    if (!runsOf(text, r)) return {};
    if (r.size() == 1 && r[0].number && r[0].size() == 8) {
        const int v = r[0].value;
        if (std::string first = dateText(v / 10000, v / 100 % 100, v % 100); v / 10000 >= 1300 && !first.empty()) return first;
        return dayAndMonth(v % 10000, v / 1000000, v / 10000 % 100);
    }
    if (r.size() != 3) return {};
    for (const Run& one : r)
        if (one.number && one.size() > 4) return {};
    // A month by its name: 2 July 2026, July 2 2026, 2026 July 2.
    for (size_t at = 0; at < 3; ++at) {
        if (r[at].number) continue;
        const int m = monthNamed(r[at].text);
        const Run &a = r[at == 0 ? 1 : 0], &b = r[at == 2 ? 1 : 2];
        if (!m || !a.number || !b.number) return {};
        if (a.size() == 4) return dateText(a.value, m, b.value);
        const std::optional<int> y = yearOf(b);
        return y ? dateText(*y, m, a.value) : std::string();
    }
    if (r[0].size() == 4) return dateText(r[0].value, r[1].value, r[2].value);
    const std::optional<int> y = yearOf(r[2]);
    return y ? dayAndMonth(*y, r[0].value, r[1].value) : std::string();
}

std::string typedTime(std::string_view text) {
    std::vector<Run> r;
    if (!runsOf(text, r)) return {};
    int half = -1;   // 0 am, 1 pm
    if (r.size() > 1 && !r.back().number) {
        // "2:30 p.m." has its letters apart.
        std::string word = r.back().text;
        r.pop_back();
        if (word == "m" && !r.empty() && !r.back().number) {
            word = r.back().text + "m";
            r.pop_back();
        }
        if (word == "am" || word == "a") half = 0;
        else if (word == "pm" || word == "p") half = 1;
        else if (word != "h") return {};
    }
    // 14h30
    if (r.size() == 3 && r[1].text == "h") r.erase(r.begin() + 1);
    if (r.empty() || r.size() > 4) return {};
    for (const Run& one : r)
        if (!one.number) return {};
    int h = r[0].value, m = 0, s = 0;
    std::string fraction;
    if (r.size() == 1) {
        if (r[0].size() > 4) return {};
        if (r[0].size() > 2) {
            m = h % 100;
            h /= 100;
        }
    } else {
        if (r[0].size() > 2 || r[1].size() != 2) return {};
        m = r[1].value;
        if (r.size() > 2) {
            if (r[2].size() != 2) return {};
            s = r[2].value;
        }
        if (r.size() > 3) {
            if (r[3].size() > 3) return {};
            fraction = "." + r[3].text;
        }
    }
    if (half >= 0) {
        if (h < 1 || h > 12) return {};
        h = h % 12 + 12 * half;
    }
    std::string v = padded(h, 2) + ":" + padded(m, 2);
    if (r.size() > 2) v += ":" + padded(s, 2) + fraction;
    return std::isnan(parseControlValue(ValueKind::Time, v)) ? std::string() : v;
}

std::string typedMonth(std::string_view text) {
    std::vector<Run> r;
    if (!runsOf(text, r)) return {};
    int y = 0, m = 0;
    if (r.size() == 1 && r[0].number && r[0].size() == 6) {
        y = r[0].value / 100;
        m = r[0].value % 100;
    } else if (r.size() == 2) {
        const bool yearFirst = r[0].number && r[0].size() == 4;
        const Run &year = r[yearFirst ? 0 : 1], &month = r[yearFirst ? 1 : 0];
        if (!year.number || year.size() != 4) return {};
        y = year.value;
        m = month.number ? month.value : monthNamed(month.text);
    }
    const std::string v = padded(y, 4) + "-" + padded(m, 2);
    return std::isnan(parseControlValue(ValueKind::Month, v)) ? std::string() : v;
}

std::string typedWeek(std::string_view text) {
    std::vector<Run> r;
    if (!runsOf(text, r)) return {};
    int y = 0, w = 0;
    for (const Run& one : r) {
        if (!one.number) {
            if (one.text != "w" && one.text != "week") return {};
        } else if (one.size() == 4 && !y) {
            y = one.value;
        } else if (one.size() <= 2 && !w) {
            w = one.value;
        } else {
            return {};
        }
    }
    const std::string v = padded(y, 4) + "-W" + padded(w, 2);
    return std::isnan(parseControlValue(ValueKind::Week, v)) ? std::string() : v;
}

}  // namespace

void setTypedMonthFirst(bool monthFirst) { s_monthFirst.store(monthFirst, std::memory_order_relaxed); }

std::string typedDateValue(ValueKind kind, const std::string& text) {
    if (!isDateKind(kind)) return {};
    if (const double v = parseControlValue(kind, text); !std::isnan(v)) return kind == ValueKind::Local ? dateValueText(kind, v) : text;
    switch (kind) {
    case ValueKind::Date: return typedDay(text);
    case ValueKind::Month: return typedMonth(text);
    case ValueKind::Week: return typedWeek(text);
    case ValueKind::Time: return typedTime(text);
    case ValueKind::Local:
        // A day, then a time: parted where both halves are one.
        for (size_t at = 1; at + 1 < text.size(); ++at) {
            if (text[at] != ' ' && text[at] != 'T' && text[at] != 't' && text[at] != ',') continue;
            const std::string day = typedDay(std::string_view(text).substr(0, at));
            if (day.empty()) continue;
            const std::string time = typedTime(std::string_view(text).substr(at + 1));
            if (!time.empty()) return dateValueText(kind, parseControlValue(kind, day + "T" + time));
        }
        return {};
    default: return {};
    }
}

}  // namespace bro::layout
