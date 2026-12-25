#include "net/rtc/media/allocation.h"

#include <algorithm>
#include <cmath>

namespace bro::net::rtc {

namespace {

constexpr double kDefaultMost = 2500;
constexpr double kOnAgain = 1.2;

double mostOf(const SenderNeed& s) {
    double most = 0;
    for (const EncodingNeed& e : s.encodings)
        if (e.active) most += e.most;
    return most;
}
double leastOf(const SenderNeed& s) {
    for (const EncodingNeed& e : s.encodings)
        if (e.active) return e.least;
    return 0;
}
double priorityOf(const SenderNeed& s) {
    double p = 0;
    for (const EncodingNeed& e : s.encodings)
        if (e.active) p = std::max(p, e.priority);
    return std::max(p, 0.01);
}

/// The smallest encodings first, each up to what is enough; what is left goes
/// to the largest that is on, and down from there.
std::vector<double> within(double kbps, const SenderNeed& s) {
    std::vector<double> out(s.encodings.size(), 0);
    double left = kbps;
    bool any = false;
    for (size_t i = 0; i < out.size(); ++i) {
        const EncodingNeed& e = s.encodings[i];
        if (!e.active) continue;
        const bool was = i < s.had.size() && s.had[i] > 0;
        // The first goes on whatever there is: a poor picture is one.
        if (any && left < e.least * (was ? 1.0 : kOnAgain)) break;
        out[i] = std::min(any ? left : std::max(left, 1.0), e.enough);
        left -= out[i];
        any = true;
        if (left <= 0) break;
    }
    for (size_t i = out.size(); i-- > 0 && left > 0;) {
        if (out[i] <= 0) continue;
        const double more = std::min(left, std::max(0.0, s.encodings[i].most - out[i]));
        out[i] += more;
        left -= more;
    }
    return out;
}

}  // namespace

EncodingNeed needOf(const EncodingSettings& s, int width, int height, size_t index, size_t count) {
    EncodingNeed n;
    n.active = s.active;
    n.priority = s.priority > 0 ? s.priority : 1;
    if (count > 1) {
        // About what a picture of its size needs to look well at 30 a second.
        const double pixels = width > 0 ? static_cast<double>(width) * height
                                        : 1280.0 * 720 / std::pow(4.0, static_cast<double>(count - 1 - index));
        n.enough = std::clamp(12.0 * std::pow(pixels, 0.75) * 30 / 1000 / 10, 60.0, 6000.0);
        n.least = n.enough * 0.3;
        n.most = n.enough * 1.6;
    } else {
        n.most = kDefaultMost;
        n.enough = n.most;
    }
    if (s.mostKbps > 0) {
        n.most = s.mostKbps;
        n.enough = std::min(n.enough, n.most);
        n.least = std::min(n.least, n.most);
    }
    return n;
}

double mostOf(const std::vector<SenderNeed>& senders) {
    double all = 0;
    for (const SenderNeed& s : senders) all += mostOf(s);
    return all;
}

std::vector<std::vector<double>> shareOut(double kbps, const std::vector<SenderNeed>& senders) {
    std::vector<double> share(senders.size(), 0);
    std::vector<bool> full(senders.size(), false);
    double left = kbps;
    for (size_t i = 0; i < senders.size(); ++i) {
        full[i] = mostOf(senders[i]) <= 0;
        if (full[i]) continue;
        share[i] = std::min(leastOf(senders[i]), left);
        left -= share[i];
    }
    // By priority; what one cannot use goes to the others.
    for (size_t round = 0; round < senders.size() + 1 && left > 0.5; ++round) {
        double weights = 0;
        for (size_t i = 0; i < senders.size(); ++i)
            if (!full[i]) weights += priorityOf(senders[i]);
        if (weights <= 0) break;
        const double each = left / weights;
        for (size_t i = 0; i < senders.size(); ++i) {
            if (full[i]) continue;
            const double room = mostOf(senders[i]) - share[i], part = each * priorityOf(senders[i]);
            full[i] = part >= room;
            const double given = std::max(0.0, std::min(part, room));
            share[i] += given;
            left -= given;
        }
    }
    std::vector<std::vector<double>> out;
    for (size_t i = 0; i < senders.size(); ++i) {
        const bool none = mostOf(senders[i]) <= 0;
        out.push_back(none ? std::vector<double>(senders[i].encodings.size(), 0) : within(share[i], senders[i]));
    }
    return out;
}

}  // namespace bro::net::rtc
