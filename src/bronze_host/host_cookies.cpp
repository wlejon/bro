// The cookie jar (host_cookies.h), one an origin, under one lock: read from its
// file on first use and written back whenever a cookie that outlives the run
// changes. Parsing, dates and which cookies a path sees are RFC 6265bis's.

#include "bronze_host/host_cookies.h"

#include "bronze_host/bronze_host.h"
#include "bronze_host/host_builder.h"
#include "bronze_host/host_events.h"  // documentUrl
#include "bronze_host/host_js_modules.h"
#include "dom/document.h"
#include "util/storage_file.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <limits>
#include <map>
#include <mutex>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

extern "C" void bro_cookie_store_main();

namespace bro::bronze_host {

namespace {

constexpr const char* kHook = "cookies";
constexpr double kSession = std::numeric_limits<double>::infinity();
constexpr double kLongestMs = 400.0 * 24 * 60 * 60 * 1000;
constexpr char kField = '\x1f';  // no cookie has a control character in it

struct Cookie {
    std::string name, value, path = "/";
    double expires = kSession;  // ms since 1970
    bool secure = false;
    std::string sameSite = "lax";
    uint64_t order = 0;  // when it was first made, among the jar's
};

struct Jar {
    std::string file;
    std::vector<Cookie> cookies;
    uint64_t nextOrder = 1;
};

struct Listener {
    std::string origin;
    RealmLink link;
};

std::mutex g_mu;
std::map<std::string, Jar> g_jars;  // by origin
std::vector<Listener> g_listeners;

double nowMs() {
    using namespace std::chrono;
    return static_cast<double>(duration_cast<milliseconds>(system_clock::now().time_since_epoch()).count());
}

std::string lowered(std::string_view s) {
    std::string out(s);
    for (char& c : out)
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    return out;
}

std::string_view trimmed(std::string_view s) {
    while (!s.empty() && (s.front() == ' ' || s.front() == '\t')) s.remove_prefix(1);
    while (!s.empty() && (s.back() == ' ' || s.back() == '\t')) s.remove_suffix(1);
    return s;
}

// ---- the file ------------------------------------------------------------------

std::vector<std::string> fieldsOf(const std::string& text, size_t count) {
    std::vector<std::string> out;
    size_t at = 0;
    while (out.size() + 1 < count) {
        const size_t end = text.find(kField, at);
        if (end == std::string::npos) return {};
        out.push_back(text.substr(at, end - at));
        at = end + 1;
    }
    out.push_back(text.substr(at));
    return out;
}

Jar& jarOf(const std::string& origin) {
    const auto [it, made] = g_jars.try_emplace(origin);
    Jar& jar = it->second;
    if (!made) return jar;
    jar.file = origin + "/.cookies.json";
    std::map<std::string, std::string> kept;
    util::readStorageFile(jar.file, kept);
    for (const auto& [key, text] : kept) {
        const std::vector<std::string> where = fieldsOf(key, 2);
        const std::vector<std::string> what = fieldsOf(text, 5);
        if (where.empty() || what.empty()) continue;
        Cookie c;
        c.path = where[0];
        c.name = where[1];
        c.expires = std::strtod(what[0].c_str(), nullptr);
        c.order = std::strtoull(what[1].c_str(), nullptr, 10);
        c.secure = what[2] == "1";
        c.sameSite = what[3];
        c.value = what[4];
        jar.nextOrder = std::max(jar.nextOrder, c.order + 1);
        jar.cookies.push_back(std::move(c));
    }
    return jar;
}

void save(const Jar& jar) {
    std::map<std::string, std::string> kept;
    for (const Cookie& c : jar.cookies) {
        if (c.expires == kSession) continue;
        kept[c.path + kField + c.name] = std::to_string(static_cast<int64_t>(c.expires)) + kField +
                                         std::to_string(c.order) + kField + (c.secure ? "1" : "0") + kField +
                                         c.sameSite + kField + c.value;
    }
    util::writeStorageFile(jar.file, kept);
}

// ---- paths ---------------------------------------------------------------------

std::string pathOfUrl(const std::string& url) {
    size_t at = url.find("://");
    at = at == std::string::npos ? std::string::npos : url.find('/', at + 3);
    if (at == std::string::npos) return "/";
    return url.substr(at, url.find_first_of("?#", at) - at);
}

// The folder a cookie without a path is for.
std::string defaultPath(const std::string& path) {
    const size_t last = path.rfind('/');
    return last == 0 || last == std::string::npos ? "/" : path.substr(0, last);
}

bool pathMatches(const std::string& path, const std::string& cookiePath) {
    if (!path.starts_with(cookiePath)) return false;
    return path.size() == cookiePath.size() || cookiePath.ends_with('/') || path[cookiePath.size()] == '/';
}

// ---- dates ---------------------------------------------------------------------

int64_t daysFromCivil(int64_t y, int m, int d) {
    y -= m <= 2;
    const int64_t era = (y >= 0 ? y : y - 399) / 400;
    const int64_t yoe = y - era * 400;
    const int64_t doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    const int64_t doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097 + doe - 719468;
}

bool isDigit(char c) { return c >= '0' && c <= '9'; }

// `least` to `most` digits at `at`, which moves past them, with no digit after.
bool number(std::string_view token, size_t& at, size_t least, size_t most, int& out) {
    const size_t start = at;
    out = 0;
    while (at < token.size() && isDigit(token[at]) && at - start < most) out = out * 10 + (token[at++] - '0');
    return at - start >= least && (at == token.size() || !isDigit(token[at]));
}

// RFC 6265 5.1.1: any order of a time, a day, a month and a year. NaN for no date.
double parseDate(std::string_view text) {
    constexpr double kNone = std::numeric_limits<double>::quiet_NaN();
    int hour = -1, minute = 0, second = 0, day = -1, month = -1, year = -1;
    size_t i = 0;
    const auto delimiter = [](unsigned char c) {
        return c == 0x09 || (c >= 0x20 && c <= 0x2F) || (c >= 0x3B && c <= 0x40) || (c >= 0x5B && c <= 0x60) ||
               (c >= 0x7B && c <= 0x7E);
    };
    while (i < text.size()) {
        while (i < text.size() && delimiter(static_cast<unsigned char>(text[i]))) ++i;
        const size_t start = i;
        while (i < text.size() && !delimiter(static_cast<unsigned char>(text[i]))) ++i;
        const std::string_view token = text.substr(start, i - start);
        if (token.empty()) break;
        size_t at = 0;
        int h = 0, m = 0, s = 0, n = 0;
        if (hour < 0 && number(token, at, 1, 2, h) && at < token.size() && token[at] == ':' &&
            number(token, ++at, 1, 2, m) && at < token.size() && token[at] == ':' && number(token, ++at, 1, 2, s)) {
            hour = h;
            minute = m;
            second = s;
            continue;
        }
        at = 0;
        if (day < 0 && number(token, at, 1, 2, n)) {
            day = n;
            continue;
        }
        if (month < 0 && token.size() >= 3) {
            constexpr std::string_view kMonths = "janfebmaraprmayjunjulaugsepoctnovdec";
            const size_t found = kMonths.find(lowered(token.substr(0, 3)));
            if (found != std::string_view::npos && found % 3 == 0) {
                month = static_cast<int>(found / 3) + 1;
                continue;
            }
        }
        at = 0;
        if (year < 0 && number(token, at, 2, 4, n)) year = n;
    }
    if (year >= 70 && year <= 99) year += 1900;
    else if (year >= 0 && year <= 69) year += 2000;
    if (hour < 0 || day < 1 || day > 31 || month < 0 || year < 1601 || hour > 23 || minute > 59 || second > 59)
        return kNone;
    constexpr int kDays[] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
    const bool leap = (year % 4 == 0 && year % 100 != 0) || year % 400 == 0;
    if (day > kDays[month - 1] + (month == 2 && leap ? 1 : 0)) return kNone;
    const double seconds =
        static_cast<double>(daysFromCivil(year, month, day)) * 86400.0 + hour * 3600.0 + minute * 60.0 + second;
    return seconds * 1000.0;
}

// ---- the jar -------------------------------------------------------------------

// In a realm that listens: the hook gets (name, value or null for one that
// went), when its page is one the cookie is for.
void tell(const Cookie& c, bool gone, const std::string& url) {
    if (!pathMatches(pathOfUrl(url), c.path)) return;
    const ev::Persistent name(ev::fromUtf8(c.name));
    const ev::Persistent value(gone ? ev::null() : ev::fromUtf8(c.value));
    const Value args[2] = {name.get(), value.get()};
    callRealmHook(kHook, args);
}

std::string runningUrl() { return documentUrl(currentHostDocument()); }

// Puts `c` in the jar of `origin`, or takes out the one it stands for when it
// is past its time.
void store(Cookie c, const std::string& origin = currentWebOrigin().key()) {
    const double now = nowMs();
    if (c.expires != kSession) c.expires = std::min(c.expires, now + kLongestMs);
    const bool gone = c.expires <= now;
    std::vector<RealmLink> hearers;
    {
        std::lock_guard<std::mutex> lock(g_mu);
        Jar& jar = jarOf(origin);
        const auto old = std::find_if(jar.cookies.begin(), jar.cookies.end(),
                                      [&](const Cookie& k) { return k.name == c.name && k.path == c.path; });
        const bool had = old != jar.cookies.end();
        const bool kept = had && old->expires != kSession;
        if (gone && !had) return;
        c.order = had ? old->order : jar.nextOrder++;
        if (had) jar.cookies.erase(old);
        if (!gone) jar.cookies.push_back(c);
        if (kept || (!gone && c.expires != kSession)) save(jar);
        for (const Listener& l : g_listeners)
            if (l.origin == origin) hearers.push_back(l.link);
    }
    for (const RealmLink& link : hearers) postToRealm(link, [c, gone] { tell(c, gone, runningUrl()); });
}

// What a page at `url` sees: the longest path first, the older first.
std::vector<Cookie> visible(const std::string& url) {
    const std::string path = pathOfUrl(url);
    const std::string origin = currentWebOrigin().key();
    const double now = nowMs();
    std::vector<Cookie> out;
    {
        std::lock_guard<std::mutex> lock(g_mu);
        Jar& jar = jarOf(origin);
        std::erase_if(jar.cookies, [now](const Cookie& c) { return c.expires <= now; });
        for (const Cookie& c : jar.cookies)
            if (pathMatches(path, c.path)) out.push_back(c);
    }
    std::sort(out.begin(), out.end(), [](const Cookie& a, const Cookie& b) {
        return a.path.size() != b.path.size() ? a.path.size() > b.path.size() : a.order < b.order;
    });
    return out;
}

bool hasPrefix(const std::string& name, std::string_view prefix) { return lowered(name).starts_with(prefix); }

// ---- cookieStore's calls ---------------------------------------------------------

// () -> name, value, name, value, ...
Value allCookies(Value, std::span<const Value>) {
    const std::vector<Cookie> cookies = visible(runningUrl());
    return hostArrayOf(cookies.size() * 2, [&cookies](size_t i) -> Value {
        const Cookie& c = cookies[i / 2];
        return ev::fromUtf8(i % 2 == 0 ? c.name : c.value);
    });
}

// (name, value, path, expires in ms or null, sameSite), checked by the module.
Value setCookie(Value, std::span<const Value> a) {
    Cookie c;
    c.name = ev::toUtf8(argAt(a, 0));
    c.value = ev::toUtf8(argAt(a, 1));
    c.path = ev::toUtf8(argAt(a, 2));
    if (c.path.empty()) c.path = defaultPath(pathOfUrl(runningUrl()));
    if (ev::isNumber(argAt(a, 3))) c.expires = numAt(a, 3);
    c.sameSite = ev::toUtf8(argAt(a, 4));
    c.secure = true;
    store(std::move(c));
    return ev::undefined();
}

Value onChange(Value, std::span<const Value> a) {
    setRealmHook(kHook, argAt(a, 0));
    return ev::undefined();
}

// The realm has a listener now.
Value listen(Value, std::span<const Value>) {
    Listener l{currentWebOrigin().key(), currentRealmLink()};
    std::lock_guard<std::mutex> lock(g_mu);
    std::erase_if(g_listeners, [&l](const Listener& o) { return o.link.sameRealm(l.link); });
    g_listeners.push_back(std::move(l));
    return ev::undefined();
}

}  // namespace

std::string documentCookies(const std::string& url) {
    std::string out;
    for (const Cookie& c : visible(url)) {
        if (!out.empty()) out += "; ";
        if (!c.name.empty()) out += c.name + "=";
        out += c.value;
    }
    return out;
}

void setDocumentCookie(const std::string& url, const std::string& text) {
    for (const char ch : text) {
        const auto c = static_cast<unsigned char>(ch);
        if ((c < 0x20 && c != '\t') || c == 0x7F) return;
    }
    std::string_view rest(text);
    const auto nextPart = [&rest] {
        const size_t end = rest.find(';');
        const std::string_view part = rest.substr(0, end);
        rest = end == std::string_view::npos ? std::string_view() : rest.substr(end + 1);
        return part;
    };

    Cookie c;
    const std::string_view pair = nextPart();
    if (const size_t eq = pair.find('='); eq == std::string_view::npos) {
        c.value = trimmed(pair);
    } else {
        c.name = trimmed(pair.substr(0, eq));
        c.value = trimmed(pair.substr(eq + 1));
    }
    if ((c.name.empty() && c.value.empty()) || c.name.size() + c.value.size() > 4096) return;

    c.path = defaultPath(pathOfUrl(url));
    bool aged = false, forDomain = false;
    while (!rest.empty()) {
        const std::string_view part = nextPart();
        const size_t eq = part.find('=');
        const std::string key = lowered(trimmed(part.substr(0, eq)));
        const std::string_view value =
            eq == std::string_view::npos ? std::string_view() : trimmed(part.substr(eq + 1));
        if (value.size() > 1024) continue;
        if (key == "expires") {
            const double at = parseDate(value);
            if (!aged && !std::isnan(at)) c.expires = at;
        } else if (key == "max-age") {
            const std::string_view digits = value.starts_with('-') ? value.substr(1) : value;
            if (digits.empty() || !std::all_of(digits.begin(), digits.end(), isDigit)) continue;
            const double seconds = value.front() == '-' ? 0 : std::strtod(std::string(digits).c_str(), nullptr);
            c.expires = seconds <= 0 ? 0 : nowMs() + seconds * 1000.0;
            aged = true;
        } else if (key == "path") {
            c.path = value.starts_with('/') ? std::string(value) : defaultPath(pathOfUrl(url));
        } else if (key == "domain") {
            // The page's own host is the only one there is.
            std::string domain = lowered(value.starts_with('.') ? value.substr(1) : value);
            if (domain.empty()) continue;
            if (domain != "app") return;
            forDomain = true;
        } else if (key == "secure") {
            c.secure = true;
        } else if (key == "httponly") {
            return;  // not a script's to make
        } else if (key == "samesite") {
            const std::string mode = lowered(value);
            c.sameSite = mode == "strict" || mode == "none" ? mode : "lax";
        }
    }
    if (c.sameSite == "none" && !c.secure) return;
    const std::string& guarded = c.name.empty() ? c.value : c.name;
    if (hasPrefix(guarded, "__secure-") && (c.name.empty() || !c.secure)) return;
    if (hasPrefix(guarded, "__host-") && (c.name.empty() || !c.secure || forDomain || c.path != "/")) return;
    if (hasPrefix(guarded, "__http-") || hasPrefix(guarded, "__host-http-")) return;
    store(std::move(c));
}

void forgetCookieJar(const std::string& origin) {
    std::lock_guard<std::mutex> lock(g_mu);
    g_jars.erase(origin);
}

std::vector<CookieRecord> originCookies(const std::string& origin) {
    const double now = nowMs();
    std::vector<CookieRecord> out;
    std::lock_guard<std::mutex> lock(g_mu);
    for (const Cookie& c : jarOf(origin).cookies) {
        if (c.expires <= now) continue;
        out.push_back({c.name, c.value, c.path, c.expires == kSession ? -1.0 : c.expires, c.secure, c.sameSite});
    }
    return out;
}

void putOriginCookie(const std::string& origin, const CookieRecord& cookie) {
    Cookie c;
    c.name = cookie.name;
    c.value = cookie.value;
    c.path = cookie.path;
    if (cookie.expires >= 0) c.expires = cookie.expires;
    c.secure = cookie.secure;
    c.sameSite = cookie.sameSite;
    store(std::move(c), origin);
}

void forgetRealmCookies(const RealmLink& link) {
    std::lock_guard<std::mutex> lock(g_mu);
    std::erase_if(g_listeners, [&link](const Listener& l) { return l.link.sameRealm(link); });
}

void installCookieStoreModule() {
    const ev::Persistent global(ev::globalValue("globalThis").value);
    ObjectBuilder native;
    native.def("on", 1, onChange);
    native.def("listen", 0, listen);
    native.def("all", 0, allCookies);
    native.def("set", 5, setCookie);
    ev::setProperty(global.get(), "__bro_cookies", native.get());
    ev::runEntry(bro_cookie_store_main);
    ev::deleteProperty(global.get(), "__bro_cookies");
    for (const char* name : {"cookieStore", "CookieStore", "CookieChangeEvent"}) adoptGlobalProperty(name);
}

}  // namespace bro::bronze_host
