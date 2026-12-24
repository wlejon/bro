#include "video/media_support.h"

#include "video/audio_decoder.h"
#include "video/media_source.h"
#ifndef __APPLE__
#include "video/vulkan_decoder.h"
#endif

#include <algorithm>
#include <cctype>

namespace bro::video {
namespace {

std::string_view trimmed(std::string_view s) {
    while (!s.empty() && (s.front() == ' ' || s.front() == '"' || s.front() == '\'')) s.remove_prefix(1);
    while (!s.empty() && (s.back() == ' ' || s.back() == '"' || s.back() == '\'')) s.remove_suffix(1);
    return s;
}

// RFC 6381's names, by their first part.
Codec codecNamed(std::string_view name) {
    const std::string_view first = name.substr(0, name.find('.'));
    if (first == "vp8") return Codec::VP8;
    if (first == "vp9" || first == "vp09") return Codec::VP9;
    if (first == "av01" || first == "av1") return Codec::AV1;
    if (first == "avc1" || first == "avc3") return Codec::H264;
    if (first == "hvc1" || first == "hev1") return Codec::H265;
    if (first == "opus") return Codec::Opus;
    if (first == "vorbis") return Codec::Vorbis;
    if (first == "flac") return Codec::FLAC;
    if (isPlayableAac(std::string(name))) return Codec::AAC;
    return Codec::Unknown;
}

bool decodesAudio(Codec codec) {
    if (codec == Codec::AAC) return true;   // (by its name: a decoder takes a stream's configuration)
    TrackInfo track;
    track.kind = TrackKind::Audio;
    track.codec = codec;
    track.sampleRate = 48000;
    track.channels = 2;
    return createAudioDecoder(track) != nullptr;
}

}  // namespace

bool decodesVideo(Codec codec) {
    switch (codec) {
        case Codec::VP8:
        case Codec::VP9:
        case Codec::AV1: return true;
        case Codec::H264:
        case Codec::H265:
#ifdef __APPLE__
            return true;
#else
            return vulkanDecodes(codec);
#endif
        default: return false;
    }
}

std::string canPlayType(std::string_view type) {
    std::string t(type);
    std::transform(t.begin(), t.end(), t.begin(), [](unsigned char c) { return char(std::tolower(c)); });
    const std::string_view all = t;
    const std::string_view container = trimmed(all.substr(0, all.find(';')));
    static constexpr std::string_view kOpened[] = {"video/webm", "audio/webm", "video/matroska", "video/x-matroska",
                                                   "audio/matroska", "audio/x-matroska", "video/mp4", "audio/mp4",
                                                   "video/x-m4v", "video/quicktime"};
    if (std::find(std::begin(kOpened), std::end(kOpened), container) == std::end(kOpened)) return "";
    const size_t at = all.find("codecs=");
    if (at == std::string_view::npos) return "maybe";
    std::string_view names = all.substr(at + 7);
    if (!names.empty() && names.front() == '"') names = names.substr(1, names.find('"', 1) - 1);
    else names = names.substr(0, names.find(';'));
    while (!names.empty()) {
        const size_t comma = names.find(',');
        const Codec codec = codecNamed(trimmed(names.substr(0, comma)));
        if (!decodesVideo(codec) && !decodesAudio(codec)) return "";
        names = comma == std::string_view::npos ? std::string_view{} : names.substr(comma + 1);
    }
    return "probably";
}

}  // namespace bro::video
