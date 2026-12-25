#pragma once
// Who gets how much of what the path carries: among the streams of a
// connection by their priorities, and within one among its simulcast
// encodings, the smallest first.

#include "net/rtc/media/media_types.h"

#include <vector>

namespace bro::net::rtc {

/// What one encoding can do with.
struct EncodingNeed {
    double least = 30;    // below it, it is not worth sending
    double enough = 500;  // from here on the next one is better served
    double most = 2500;
    double priority = 1;
    bool active = true;
};

/// By its settings and its size; `width` 0 when that is not known yet.
EncodingNeed needOf(const EncodingSettings& settings, int width, int height, size_t index, size_t count);

/// One sender: its encodings, smallest first, and what each had before.
struct SenderNeed {
    std::vector<EncodingNeed> encodings;
    std::vector<double> had;  // kbit/s; 0 for one that was off
};

/// kbit/s for each encoding of each sender, 0 for one that is off. An encoding
/// is turned on only when there is a fifth more than it needs, so that it does
/// not go on and off.
std::vector<std::vector<double>> shareOut(double kbps, const std::vector<SenderNeed>& senders);

/// What all of them would take.
double mostOf(const std::vector<SenderNeed>& senders);

}  // namespace bro::net::rtc
