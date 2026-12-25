#include "layout/control_value.h"

#include "dom/element.h"
#include "layout/color_value.h"
#include "layout/date_value.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <utility>

namespace bro::layout {

namespace {

bool isAlnum(char c) { return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'); }
bool isSpace(char c) { return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f'; }

std::string withoutBreaks(std::string v) {
    std::erase_if(v, [](char c) { return c == '\n' || c == '\r'; });
    return v;
}

std::string trimmed(std::string_view v) {
    while (!v.empty() && isSpace(v.front())) v.remove_prefix(1);
    while (!v.empty() && isSpace(v.back())) v.remove_suffix(1);
    return std::string(v);
}

DomainToAscii s_domainToAscii = nullptr;

std::string withAsciiDomain(std::string address) {
    const size_t at = address.find('@');
    if (!s_domainToAscii || at == std::string::npos) return address;
    const std::string_view domain = std::string_view(address).substr(at + 1);
    if (std::all_of(domain.begin(), domain.end(), [](char c) { return static_cast<unsigned char>(c) < 0x80; })) return address;
    const std::optional<std::string> ascii = s_domainToAscii(domain);
    return ascii ? address.substr(0, at + 1) + *ascii : address;
}

std::string sanitizedRange(const dom::Element* el, std::string value) {
    const ValueRange r = valueRangeOf(el, ValueKind::Number);
    const double given = parseControlValue(ValueKind::Number, value);
    double v = given;
    if (std::isnan(v)) v = r.max < r.min ? r.min : r.min + (r.max - r.min) / 2.0;
    if (v > r.max) v = r.max;
    if (v < r.min) v = r.min;
    if (!r.onStep(v)) {
        double at = std::floor((v - r.base) / r.step + 0.5);
        if (r.base + at * r.step > r.max + 1e-9 && r.max >= r.min) at -= 1.0;
        if (r.base + at * r.step < r.min - 1e-9) at += 1.0;
        const double to = tidyNumber(r.base + at * r.step);
        if (!(to > r.max) && !(to < r.min)) v = to;
    }
    return v == given ? value : numberText(v);
}

}  // namespace

std::string sanitizeValue(const dom::Element* el, dom::InputKind kind, std::string value) {
    using dom::InputKind;
    switch (kind) {
        case InputKind::Text:
        case InputKind::Search:
        case InputKind::Tel:
        case InputKind::Password: return withoutBreaks(std::move(value));
        case InputKind::Url: return trimmed(withoutBreaks(std::move(value)));
        case InputKind::Email: {
            value = trimmed(withoutBreaks(std::move(value)));
            if (!el || !el->hasAttribute("multiple")) return withAsciiDomain(std::move(value));
            std::string out;
            const std::vector<std::string> all = emailAddresses(el, value);
            for (size_t i = 0; i < all.size(); ++i) out += (i ? "," : "") + withAsciiDomain(all[i]);
            return out;
        }
        case InputKind::Number: return std::isnan(parseControlValue(ValueKind::Number, value)) ? std::string() : value;
        case InputKind::Date: return std::isnan(parseControlValue(ValueKind::Date, value)) ? std::string() : value;
        case InputKind::Month: return std::isnan(parseControlValue(ValueKind::Month, value)) ? std::string() : value;
        case InputKind::Week: return std::isnan(parseControlValue(ValueKind::Week, value)) ? std::string() : value;
        case InputKind::Time: return std::isnan(parseControlValue(ValueKind::Time, value)) ? std::string() : value;
        case InputKind::LocalDateTime:
            return dateValueText(ValueKind::Local, parseControlValue(ValueKind::Local, value));
        case InputKind::Range: return sanitizedRange(el, std::move(value));
        case InputKind::Color: return sanitizedColorValue(el, value);
        default: return value;
    }
}

void setDomainToAscii(DomainToAscii fn) { s_domainToAscii = fn; }

std::vector<std::string> emailAddresses(const dom::Element* el, const std::string& value) {
    std::vector<std::string> out;
    if (!el || !el->hasAttribute("multiple")) {
        out.push_back(value);
        return out;
    }
    size_t from = 0;
    for (;;) {
        const size_t comma = value.find(',', from);
        out.push_back(trimmed(std::string_view(value).substr(from, comma == std::string::npos ? comma : comma - from)));
        if (comma == std::string::npos) return out;
        from = comma + 1;
    }
}

bool isEmailAddress(std::string_view a) {
    const size_t at = a.find('@');
    if (at == std::string_view::npos || at == 0) return false;
    for (const char c : a.substr(0, at))
        if (!isAlnum(c) && std::string_view(".!#$%&'*+/=?^_`{|}~-").find(c) == std::string_view::npos) return false;
    std::string_view host = a.substr(at + 1);
    for (;;) {
        const size_t dot = host.find('.');
        const std::string_view label = host.substr(0, dot);
        if (label.empty() || label.size() > 63 || label.front() == '-' || label.back() == '-') return false;
        // A name in another script is one too: its letters are sent as punycode.
        for (const char c : label)
            if (!isAlnum(c) && c != '-' && static_cast<unsigned char>(c) < 0x80) return false;
        if (dot == std::string_view::npos) return true;
        host.remove_prefix(dot + 1);
    }
}

bool isAbsoluteUrl(std::string_view url) {
    const size_t colon = url.find(':');
    if (colon == std::string_view::npos || colon == 0 || isAlnum(url[0]) == (url[0] >= '0' && url[0] <= '9')) return false;
    std::string scheme;
    for (const char c : url.substr(0, colon)) {
        if (!isAlnum(c) && c != '+' && c != '-' && c != '.') return false;
        scheme += c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c;
    }
    if (scheme != "http" && scheme != "https" && scheme != "ftp" && scheme != "ws" && scheme != "wss") return true;
    std::string_view rest = url.substr(colon + 1);
    while (!rest.empty() && (rest.front() == '/' || rest.front() == '\\')) rest.remove_prefix(1);
    std::string_view host = rest.substr(0, rest.find_first_of("/\\?#"));
    if (const size_t user = host.rfind('@'); user != std::string_view::npos) host.remove_prefix(user + 1);
    if (!host.empty() && host.front() == '[') return host.find(']') != std::string_view::npos;
    if (const size_t port = host.find(':'); port != std::string_view::npos) {
        for (const char c : host.substr(port + 1))
            if (c < '0' || c > '9') return false;
        if (host.size() - port > 6) return false;
        host = host.substr(0, port);
    }
    if (host.empty()) return false;
    return std::none_of(host.begin(), host.end(), [](char c) {
        return static_cast<unsigned char>(c) <= 0x20 || c == 0x7F || std::string_view("<>[]^|\"`{}").find(c) != std::string_view::npos;
    });
}

std::string numberText(double v) {
    if (std::isnan(v)) return "NaN";
    if (std::isinf(v)) return v > 0 ? "Infinity" : "-Infinity";
    if (v == 0) return "0";
    char buf[40];
    for (int places = 0; places < 17; ++places) {
        std::snprintf(buf, sizeof buf, "%.*e", places, std::fabs(v));
        if (std::strtod(buf, nullptr) == std::fabs(v)) break;
    }
    // "d.ddde[+-]xx" as its digits and where the point falls in them.
    std::string digits;
    const char* p = buf;
    for (; *p && *p != 'e'; ++p)
        if (*p >= '0' && *p <= '9') digits += *p;
    const int point = std::atoi(p + 1) + 1, count = static_cast<int>(digits.size());
    std::string out = v < 0 ? "-" : "";
    if (count <= point && point <= 21) return out + digits + std::string(static_cast<size_t>(point - count), '0');
    if (0 < point && point <= 21) return out + digits.substr(0, static_cast<size_t>(point)) + "." + digits.substr(static_cast<size_t>(point));
    if (-6 < point && point <= 0) return out + "0." + std::string(static_cast<size_t>(-point), '0') + digits;
    const int e = point - 1;
    out += digits[0];
    if (count > 1) out += "." + digits.substr(1);
    return out + "e" + (e < 0 ? "-" : "+") + std::to_string(std::abs(e));
}

double tidyNumber(double v) {
    char t[40];
    std::snprintf(t, sizeof t, "%.12g", v);
    return std::strtod(t, nullptr);
}

int lengthLimit(const dom::Element* el, const char* attribute) {
    if (!el || !el->hasAttribute(attribute)) return -1;
    const std::string text = trimmed(el->getAttribute(attribute));
    if (text.empty() || (text[0] != '+' && (text[0] < '0' || text[0] > '9'))) return -1;
    const long n = std::strtol(text.c_str(), nullptr, 10);
    return n < 0 || n > 0x7fffffffL ? -1 : static_cast<int>(n);
}

}  // namespace bro::layout
