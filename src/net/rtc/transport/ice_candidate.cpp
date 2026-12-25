#include "net/rtc/transport/ice_candidate.h"

#include <algorithm>
#include <charconv>
#include <vector>

namespace bro::net::rtc {

namespace {

constexpr size_t kLongestLine = 1024;

bool same(std::string_view a, std::string_view lower) {
    return a.size() == lower.size() && std::equal(a.begin(), a.end(), lower.begin(), [](char x, char y) {
        return (x >= 'A' && x <= 'Z' ? static_cast<char>(x + 32) : x) == y;
    });
}

template <typename T>
bool number(std::string_view text, T& out) {
    const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), out);
    return !text.empty() && error == std::errc{} && end == text.data() + text.size();
}

bool iceChars(std::string_view text) {
    return std::all_of(text.begin(), text.end(), [](char c) {
        return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '+' || c == '/';
    });
}

bool mdnsName(std::string_view text) {
    constexpr std::string_view kEnd = ".local";
    if (text.size() <= kEnd.size() || text.size() > 253 || !same(text.substr(text.size() - kEnd.size()), kEnd)) return false;
    return std::all_of(text.begin(), text.end(), [](char c) {
        return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-' || c == '.';
    });
}

}  // namespace

const char* iceTypeName(Candidate::Type type) {
    switch (type) {
        case Candidate::Type::Host: return "host";
        case Candidate::Type::ServerReflexive: return "srflx";
        case Candidate::Type::PeerReflexive: return "prflx";
        case Candidate::Type::Relayed: return "relay";
    }
    return "host";
}

uint32_t icePriority(Candidate::Type type, uint16_t localPreference) {
    uint32_t preference = 0;
    switch (type) {
        case Candidate::Type::Host: preference = 126; break;
        case Candidate::Type::PeerReflexive: preference = 110; break;
        case Candidate::Type::ServerReflexive: preference = 100; break;
        case Candidate::Type::Relayed: preference = 0; break;
    }
    return preference << 24 | uint32_t{localPreference} << 8 | 255;
}

std::optional<NetAddress> makeAddress(std::string_view host, uint16_t port) {
    if (host.empty() || host.size() > 64 || port == 0) return std::nullopt;
    std::string text;
    if (host.find(':') != std::string_view::npos) text.append("[").append(host).append("]");
    else text.append(host);
    return NetAddress::parse(text + ":" + std::to_string(port));
}

std::string hostOf(const NetAddress& address) {
    std::string text = address.toString();
    text.resize(text.rfind(':'));
    if (!text.empty() && text.front() == '[') text = text.substr(1, text.size() - 2);
    if (const size_t percent = text.find('%'); percent != std::string::npos) text.resize(percent);
    return text;
}

std::string Candidate::toString() const {
    std::string line = "candidate:" + foundation + " " + std::to_string(component) + (udp ? " udp " : " tcp ") +
                       std::to_string(priority) + " " + host + " " + std::to_string(port) + " typ " + iceTypeName(type);
    if (!relatedHost.empty()) line += " raddr " + relatedHost + " rport " + std::to_string(relatedPort);
    if (!ufrag.empty()) line += " ufrag " + ufrag;
    return line;
}

std::optional<Candidate> Candidate::parse(std::string_view line) {
    if (line.size() > kLongestLine) return std::nullopt;
    if (line.starts_with("a=")) line.remove_prefix(2);
    if (line.starts_with("candidate:")) line.remove_prefix(10);
    std::vector<std::string_view> words;
    while (!line.empty()) {
        const size_t space = std::min(line.find_first_of(" \t\r\n"), line.size());
        if (space > 0) words.push_back(line.substr(0, space));
        line.remove_prefix(std::min(space + 1, line.size()));
    }
    if (words.size() < 8 || !same(words[6], "typ")) return std::nullopt;

    Candidate c;
    if (words[0].size() > 32 || !iceChars(words[0])) return std::nullopt;
    c.foundation = words[0];
    if (!number(words[1], c.component) || c.component < 1 || c.component > 256) return std::nullopt;
    c.udp = same(words[2], "udp");
    if (!number(words[3], c.priority) || !number(words[5], c.port)) return std::nullopt;
    c.host = words[4];
    if (same(words[7], "host")) c.type = Type::Host;
    else if (same(words[7], "srflx")) c.type = Type::ServerReflexive;
    else if (same(words[7], "prflx")) c.type = Type::PeerReflexive;
    else if (same(words[7], "relay")) c.type = Type::Relayed;
    else return std::nullopt;
    if (!makeAddress(c.host, 1)) {
        if (!mdnsName(c.host)) return std::nullopt;
        for (char& x : c.host)
            if (x >= 'A' && x <= 'Z') x = static_cast<char>(x + 32);
    }

    // The rest comes in pairs, of which others may be made up later.
    for (size_t i = 8; i + 1 < words.size(); i += 2) {
        const std::string_view value = words[i + 1];
        if (same(words[i], "raddr")) c.relatedHost = value;
        else if (same(words[i], "rport")) (void)number(value, c.relatedPort);
        else if (same(words[i], "ufrag") && value.size() <= 256 && iceChars(value)) c.ufrag = value;
    }
    return c;
}

std::optional<NetAddress> Candidate::address() const { return makeAddress(host, port); }

}  // namespace bro::net::rtc
