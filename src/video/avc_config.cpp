#include "video/avc_config.h"

#include "video/bitstream.h"

namespace bro::video {

namespace {
enum Unit { kSequence = 7, kPicture = 8, kDelimiter = 9 };
int unitOf(std::span<const uint8_t> nal) { return nal[0] & 31; }
} // namespace

std::vector<uint8_t> avcCodecPrivate(std::span<const uint8_t> annexB) {
    std::span<const uint8_t> sequence, picture;
    eachNalAnnexB(annexB, [&](std::span<const uint8_t> nal) {
        if (unitOf(nal) == kSequence && sequence.empty()) sequence = nal;
        if (unitOf(nal) == kPicture && picture.empty()) picture = nal;
    });
    if (sequence.size() < 4 || picture.empty()) return {};
    std::vector<uint8_t> out{1, sequence[1], sequence[2], sequence[3], 0xff};   // lengths of four bytes
    const auto put = [&](uint8_t count, std::span<const uint8_t> nal) {
        out.push_back(count);
        out.push_back(static_cast<uint8_t>(nal.size() >> 8));
        out.push_back(static_cast<uint8_t>(nal.size()));
        out.insert(out.end(), nal.begin(), nal.end());
    };
    put(0xe1, sequence);
    put(1, picture);
    // The high profiles say their samples once more: 4:2:0 of eight bits.
    const int profile = sequence[1];
    if (profile == 100 || profile == 110 || profile == 122 || profile == 144) out.insert(out.end(), {0xfd, 0xf8, 0xf8, 0});
    return out;
}

std::vector<uint8_t> avcSample(std::span<const uint8_t> annexB) {
    std::vector<uint8_t> out;
    out.reserve(annexB.size() + 16);
    eachNalAnnexB(annexB, [&](std::span<const uint8_t> nal) {
        const int unit = unitOf(nal);
        if (unit == kSequence || unit == kPicture || unit == kDelimiter) return;
        for (int shift = 24; shift >= 0; shift -= 8) out.push_back(static_cast<uint8_t>(nal.size() >> shift));
        out.insert(out.end(), nal.begin(), nal.end());
    });
    return out;
}

} // namespace bro::video
