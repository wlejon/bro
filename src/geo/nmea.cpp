// What GPS receivers say: NMEA 0183's GGA, RMC, GLL, VTG and ZDA sentences.

#include "geo/roads.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>

namespace bro::geo {

namespace {

double decimal(std::string_view s) { return s.empty() ? kNaN : std::strtod(std::string(s).c_str(), nullptr); }
int digits(std::string_view s, size_t at) { return at + 2 <= s.size() && s[at] >= '0' && s[at] <= '9' && s[at + 1] >= '0' && s[at + 1] <= '9' ? (s[at] - '0') * 10 + (s[at + 1] - '0') : -1; }

// "4916.45" and "N": degrees and minutes.
double angle(std::string_view s, std::string_view side) {
    const double v = decimal(s);
    if (std::isnan(v) || side.empty()) return kNaN;
    const double degrees = std::floor(v / 100), a = degrees + (v - degrees * 100) / 60;
    return side[0] == 'S' || side[0] == 'W' ? -a : a;
}

bool sound(std::string_view s) {  // between `$` and the line's end
    const size_t star = s.rfind('*');
    if (star == std::string_view::npos) return true;
    if (star + 3 > s.size()) return false;
    unsigned sum = 0;
    for (const char c : s.substr(0, star)) sum ^= static_cast<unsigned char>(c);
    return std::strtoul(std::string(s.substr(star + 1, 2)).c_str(), nullptr, 16) == sum;
}

}  // namespace

Layer readNmea(std::string_view text) {
    struct Fix {
        std::string clock;
        Pt at{kNaN, kNaN};
        double altitude = kNaN, quality = kNaN, satellites = kNaN, hdop = kNaN, speed = kNaN, course = kNaN;
        bool good = true;
    };
    Layer out;
    out.name = "fixes";
    Fix fix;
    std::string day;
    const auto close = [&] {
        if (fix.good && std::isfinite(fix.at.x) && std::isfinite(fix.at.y) && std::fabs(fix.at.y) <= 90) {
            out.point(fix.at, fix.altitude);
            out.closePart(Part::Points);
            const std::string& c = fix.clock;
            std::string when;
            if (c.size() >= 6 && digits(c, 0) >= 0 && digits(c, 2) >= 0 && digits(c, 4) >= 0)
                when = (day.empty() ? "" : day + "T") + c.substr(0, 2) + ":" + c.substr(2, 2) + ":" + c.substr(4) + "Z";
            out.cell("time", when.empty() ? Cell() : Cell::string(when));
            out.cell("quality", Cell::number(fix.quality));
            out.cell("satellites", Cell::number(fix.satellites));
            out.cell("hdop", Cell::number(fix.hdop));
            out.cell("altitude", Cell::number(fix.altitude));
            out.cell("speed", Cell::number(fix.speed));
            out.cell("course", Cell::number(fix.course));
            out.closeFeature();
        }
        fix = {};
    };
    // Sentences of one second belong together.
    const auto at = [&](std::string_view clock) {
        if (!fix.clock.empty() && fix.clock != clock) close();
        fix.clock = clock;
    };
    size_t read = 0;
    for (size_t from = 0; from < text.size();) {
        const size_t end = std::min(text.find_first_of("\r\n", from), text.size());
        std::string_view line = text.substr(from, end - from);
        from = end + 1;
        const size_t dollar = line.find('$');  // a log may put a time before it
        if (dollar == std::string_view::npos) continue;
        line = line.substr(dollar + 1);
        while (!line.empty() && line.back() == ' ') line.remove_suffix(1);
        if (!sound(line)) continue;
        line = line.substr(0, line.rfind('*'));
        std::vector<std::string_view> f;
        for (size_t a = 0; a <= line.size();) {
            const size_t b = std::min(line.find(',', a), line.size());
            f.push_back(line.substr(a, b - a));
            a = b + 1;
        }
        if (f[0].size() < 5) continue;
        f.resize(std::max<size_t>(f.size(), 16));
        const std::string_view kind = f[0].substr(f[0].size() - 3);
        ++read;
        if (kind == "GGA") {
            at(f[1]);
            const Pt p{angle(f[4], f[5]), angle(f[2], f[3])};
            if (std::isfinite(p.x) && std::isfinite(p.y)) fix.at = p;
            fix.quality = decimal(f[6]);
            if (fix.quality == 0) fix.good = false;
            fix.satellites = decimal(f[7]);
            fix.hdop = decimal(f[8]);
            fix.altitude = decimal(f[9]);
        } else if (kind == "RMC") {
            at(f[1]);
            if (f[2] == "V") fix.good = false;
            const Pt p{angle(f[5], f[6]), angle(f[3], f[4])};
            if (std::isnan(fix.at.x) && std::isfinite(p.x) && std::isfinite(p.y)) fix.at = p;
            fix.speed = decimal(f[7]) * 1852 / 3600;
            fix.course = decimal(f[8]);
            const int d = digits(f[9], 0), m = digits(f[9], 2), y = digits(f[9], 4);
            if (d > 0 && m > 0 && y >= 0) {
                char buf[16];
                std::snprintf(buf, sizeof buf, "%04d-%02d-%02d", y < 80 ? 2000 + y : 1900 + y, m, d);
                day = buf;
            }
        } else if (kind == "GLL") {
            at(f[5]);
            if (f[6] == "V") fix.good = false;
            const Pt p{angle(f[3], f[4]), angle(f[1], f[2])};
            if (std::isnan(fix.at.x) && std::isfinite(p.x) && std::isfinite(p.y)) fix.at = p;
        } else if (kind == "VTG") {
            if (const double k = decimal(f[7]); !std::isnan(k)) fix.speed = k / 3.6;
            if (std::isnan(fix.course)) fix.course = decimal(f[1]);
        } else if (kind == "ZDA" && f[4].size() == 4 && digits(f[2], 0) > 0 && digits(f[3], 0) > 0) {
            day = std::string(f[4]) + "-" + std::string(f[3]) + "-" + std::string(f[2]);
        }
    }
    close();
    if (!read) fail("the text has no NMEA sentences");
    return out;
}

}  // namespace bro::geo
