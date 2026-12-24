// Smoke test for the bro video pipeline. Reads a WebM or MP4 file, lists its
// tracks, decodes a handful of video frames and audio packets, and
// prints what it saw. Not part of the shipped binary — built only via
// the bro_videoinspect target.
//
// With --packets [seek seconds] it writes every packet instead, one a line:
// track, pts in ns, bytes, K for a key frame, and the CRC-32 of its bytes. What to
// hold beside `ffprobe -show_packets -show_data_hash CRC32`.

#include "video/audio_decoder.h"
#include "video/video_decoder.h"
#include "video/media_backend.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

using namespace bro::video;

namespace {

const char* codecName(Codec c) {
    switch (c) {
        case Codec::VP8:        return "VP8";
        case Codec::VP9:        return "VP9";
        case Codec::AV1:        return "AV1";
        case Codec::H264:       return "H.264";
        case Codec::H265:       return "H.265";
        case Codec::MPEG2Video: return "MPEG-2";
        case Codec::MPEG4:      return "MPEG-4";
        case Codec::ProRes:     return "ProRes";
        case Codec::Opus:       return "Opus";
        case Codec::Vorbis:     return "Vorbis";
        case Codec::AAC:        return "AAC";
        case Codec::MP3:        return "MP3";
        case Codec::FLAC:       return "FLAC";
        case Codec::AC3:        return "AC-3";
        case Codec::EAC3:       return "E-AC-3";
        case Codec::PCM:        return "PCM";
        case Codec::Other:      return "other";
        default:                return "unknown";
    }
}

/// The file by whichever of the backends knows it.
std::unique_ptr<MediaSource> openFile(const std::string& path) {
    for (const MediaBackend& b : mediaBackends())
        if (auto source = b.open(path)) return source;
    return nullptr;
}

int listPackets(MediaSource& source, const char* seek) {
    if (seek && !source.seekTo(static_cast<TimeNs>(std::atof(seek) * 1e9))) return 1;
    MediaPacket p;
    while (source.readPacket(p)) {
        uint32_t sum = ~0u;
        for (const uint8_t b : *p.data) {
            sum ^= b;
            for (int i = 0; i < 8; ++i) sum = sum >> 1 ^ (sum & 1 ? 0xedb88320u : 0u);
        }
        sum = ~sum;
        std::printf("%u %lld %zu %c %08x\n", p.trackId, static_cast<long long>(p.pts), p.data->size(), p.keyframe ? 'K' : '_', sum);
    }
    return 0;
}

} // namespace

int main(int argc, char** argv) {
    if (argc < 2) {
        std::fprintf(stderr, "usage: %s <file> [max_video_frames=16] [max_audio_packets=16] | --packets [from seconds]\n", argv[0]);
        return 2;
    }
    const std::string path = argv[1];
    const int maxVideo = argc > 2 ? std::atoi(argv[2]) : 16;
    const int maxAudio = argc > 3 ? std::atoi(argv[3]) : 16;

    const std::unique_ptr<MediaSource> opened = openFile(path);
    if (!opened) {
        std::fprintf(stderr, "no backend reads it\n");
        return 1;
    }
    MediaSource& demux = *opened;
    if (argc > 2 && std::strcmp(argv[2], "--packets") == 0) return listPackets(demux, argc > 3 ? argv[3] : nullptr);

    std::printf("file: %s\n", path.c_str());
    std::printf("tracks: %zu\n", demux.tracks().size());

    uint32_t videoTrackId = 0;
    uint32_t audioTrackId = 0;
    std::unique_ptr<VideoDecoder> vdec;
    std::unique_ptr<AudioDecoder> adec;

    for (const auto& t : demux.tracks()) {
        if (t.kind == TrackKind::Video) {
            std::printf("  #%u video  %s  %ux%u  dur=%.3fs\n",
                        t.id, codecName(t.codec), t.width, t.height,
                        t.durationNs / 1e9);
            if (!videoTrackId) { videoTrackId = t.id; vdec = createVideoDecoder(t); }
        } else {
            std::printf("  #%u audio  %s  %u Hz  %u ch  dur=%.3fs\n",
                        t.id, codecName(t.codec), t.sampleRate, t.channels,
                        t.durationNs / 1e9);
            if (!audioTrackId) { audioTrackId = t.id; adec = createAudioDecoder(t); }
        }
    }

    int videoSeen = 0, audioSeen = 0;
    MediaPacket pkt;
    while ((videoSeen < maxVideo || audioSeen < maxAudio) && demux.readPacket(pkt)) {
        if (pkt.trackId == videoTrackId && vdec) {
            if (!vdec->decode(pkt)) {
                std::printf("  video decode error at pts=%.3fs\n", pkt.pts / 1e9);
                continue;
            }
            VideoFrame frame;
            while (vdec->nextFrame(frame) && videoSeen < maxVideo) {
                std::printf("  V[%d] pts=%.3fs %ux%u keyframe=%d\n",
                            videoSeen, frame.pts / 1e9, frame.width, frame.height, pkt.keyframe);
                ++videoSeen;
            }
        } else if (pkt.trackId == audioTrackId && adec) {
            AudioFrame frame;
            if (adec->decode(pkt, frame) && audioSeen < maxAudio) {
                std::printf("  A[%d] pts=%.3fs %zu samples (%u ch, %u Hz)\n",
                            audioSeen, frame.pts / 1e9, frame.samples.size() / frame.channels,
                            frame.channels, frame.sampleRate);
                ++audioSeen;
            }
        }
    }

    std::printf("decoded: %d video frame(s), %d audio packet(s)\n", videoSeen, audioSeen);
    return 0;
}
