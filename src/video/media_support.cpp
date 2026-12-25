#include "video/media_support.h"

#include "video/audio_decoder.h"
#include "video/media_source.h"
#ifndef __APPLE__
#include "video/vulkan_decoder.h"
#endif

#include <algorithm>
#include <cctype>
#include <initializer_list>
#include <vector>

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
    if (first == "vp8" || first == "vp08") return Codec::VP8;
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

// A MIME type in lower case: what is before its first semicolon, and what its
// codecs= lists.
struct MimeType {
    std::string base;
    std::vector<std::string> codecs;
};

MimeType readMimeType(std::string type) {
    for (auto& c : type) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    auto trim = [](std::string s) {
        while (!s.empty() && std::isspace(static_cast<unsigned char>(s.front()))) s.erase(s.begin());
        while (!s.empty() && std::isspace(static_cast<unsigned char>(s.back()))) s.pop_back();
        return s;
    };
    MimeType out;
    out.base = trim(type.substr(0, type.find(';')));
    std::vector<std::string>& codecs = out.codecs;
    if (size_t at = type.find("codecs="); at != std::string::npos) {
        std::string list = type.substr(at + 7);
        if (size_t semi = list.find(';'); semi != std::string::npos) list.resize(semi);
        std::string cur;
        for (char c : list) {
            if (c == '"' || c == '\'') continue;
            if (c == ',') { codecs.push_back(trim(cur)); cur.clear(); }
            else cur += c;
        }
        if (!trim(cur).empty()) codecs.push_back(trim(cur));
    }
    return out;
}

}  // namespace

// bro.media.canDecode(type) -> '' | 'maybe' | 'probably', shaped like
// HTMLMediaElement.canPlayType: whether broaudio decodes a file of `type`
// (decodeAudioData, createClipFromFile, createStreamFromFile, bro.media.peaks)
// on this machine. `type` is a MIME type, with or without codecs=
// ('audio/mp4; codecs="mp4a.40.2"'), or a file extension ('.m4a', 'flac').
// AAC is LC, HE and HE v2; Opus only in a build with libopus.
std::string audioDecodeSupport(std::string type) {
    auto [base, codecs] = readMimeType(std::move(type));
    const bool opus = BROAUDIO_HAS_OPUS != 0;
    // An extension, with or without its dot.
    if (base.find('/') == std::string::npos) {
        if (!base.empty() && base[0] == '.') base.erase(0, 1);
        if (base == "wav" || base == "mp3" || base == "flac") return "probably";
        if (base == "ogg" || base == "oga") return opus ? "probably" : "maybe";  // Vorbis or Opus inside
        if (base == "opus") return opus ? "probably" : "";
        if (base == "m4a" || base == "m4b" || base == "mp4") return "probably";
        return "";
    }
    auto allCodecs = [&](std::initializer_list<const char*> prefixes) {
        for (const auto& c : codecs) {
            bool ok = false;
            for (const char* p : prefixes) ok = ok || c.rfind(p, 0) == 0;
            if (!ok) return false;
        }
        return true;
    };
    if (base == "audio/wav" || base == "audio/x-wav" || base == "audio/wave" || base == "audio/vnd.wave")
        return codecs.empty() || allCodecs({"1", "3"}) ? "probably" : "";
    if (base == "audio/mpeg" || base == "audio/mp3")
        return codecs.empty() || allCodecs({"mp3", "mp4a.6b", "mp4a.69"}) ? "probably" : "";
    if (base == "audio/flac" || base == "audio/x-flac") return "probably";
    if (base == "audio/ogg" || base == "application/ogg") {
        if (codecs.empty()) return opus ? "probably" : "maybe";
        for (const auto& c : codecs) {
            if (c == "vorbis") continue;
            if (c == "opus" && opus) continue;
            return "";
        }
        return "probably";
    }
    if (base == "audio/opus") return opus ? "probably" : "";
    if (base == "audio/mp4" || base == "audio/x-m4a" || base == "audio/m4a" || base == "audio/x-m4b") {
        if (codecs.empty()) return "maybe";  // MP4 can hold more than AAC
        const bool known = std::all_of(codecs.begin(), codecs.end(), [](const std::string& c) { return isPlayableAac(c); });
        return known ? "probably" : "";
    }
    return "";
}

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
    if (t.find('/') != std::string::npos)
        if (std::string sound = audioDecodeSupport(t); !sound.empty()) return sound;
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
