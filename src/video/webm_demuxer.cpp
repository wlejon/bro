#include "video/webm_demuxer.h"

#include <mkvparser/mkvparser.h>
#include <mkvparser/mkvreader.h>

#include <cmath>
#include <cstring>

namespace bro::video {

namespace {

Codec codecFromWebmId(const char* id) {
    if (!id) return Codec::Unknown;
    if (std::strcmp(id, "V_VP9") == 0) return Codec::VP9;
    if (std::strcmp(id, "V_VP8") == 0) return Codec::VP8;
    if (std::strcmp(id, "V_AV1") == 0) return Codec::AV1;
    if (std::strcmp(id, "V_MPEG4/ISO/AVC") == 0) return Codec::H264;
    if (std::strcmp(id, "V_MPEGH/ISO/HEVC") == 0) return Codec::H265;
    if (std::strcmp(id, "A_OPUS") == 0) return Codec::Opus;
    if (std::strcmp(id, "A_VORBIS") == 0) return Codec::Vorbis;
    return Codec::Unknown;
}

// Matroska keeps a rotation in the Video Projection element's ProjectionPoseRoll:
// a clockwise roll about the forward vector, which is exactly how far the
// decoded picture has to be turned clockwise to be the right way up. Only a
// rectangular projection with no yaw and no pitch means "this picture is
// sideways" — anything else is a spherical or cube-mapped video, which is not
// a rotation at all and must not be read as one.
//
// Only quarter turns are taken. A container may say 89.9 (the field is a
// float) and a size can only be swapped or not, so anything off a quarter turn
// is reported as no rotation rather than as an angle nothing can honour.
//
// "Absent" is spelt as FLT_MAX by libwebm, but its kValueNotPresent constant
// is not exported by the vcpkg unofficial-libwebm build and referencing it
// fails to link — the same thing the encoder hit with the codec-id literals.
// A finite angle inside a plausible range is the same question asked of the
// value itself, and it does not depend on a symbol being exported.
int rotationFromProjection(const mkvparser::Projection* p) {
    if (!p || p->type != mkvparser::Projection::kRectangular) return 0;
    auto stated = [](float v) { return std::isfinite(v) && std::fabs(v) < 1.0e6f; };
    if (stated(p->pose_yaw)   && p->pose_yaw   != 0.0f) return 0;
    if (stated(p->pose_pitch) && p->pose_pitch != 0.0f) return 0;
    if (!stated(p->pose_roll)) return 0;

    const float roll = p->pose_roll;
    const int quarter = static_cast<int>(roll < 0 ? roll / 90.0f - 0.5f
                                                  : roll / 90.0f + 0.5f);
    if (roll - quarter * 90.0f > 0.5f || roll - quarter * 90.0f < -0.5f) return 0;
    return ((quarter % 4) + 4) % 4 * 90;
}

} // namespace

WebMDemuxer::WebMDemuxer() = default;
WebMDemuxer::~WebMDemuxer() = default;

bool WebMDemuxer::open(const std::string& path) {
    reader_ = std::make_unique<mkvparser::MkvReader>();
    if (reader_->Open(path.c_str()) != 0) {
        lastError_ = "failed to open file: " + path;
        reader_.reset();
        return false;
    }

    long long pos = 0;
    mkvparser::EBMLHeader ebml;
    if (ebml.Parse(reader_.get(), pos) != 0) {
        lastError_ = "not a valid EBML file";
        return false;
    }

    mkvparser::Segment* rawSegment = nullptr;
    if (mkvparser::Segment::CreateInstance(reader_.get(), pos, rawSegment) != 0 || !rawSegment) {
        lastError_ = "failed to create segment";
        return false;
    }
    segment_.reset(rawSegment);

    if (segment_->Load() != 0) {
        lastError_ = "failed to load segment";
        return false;
    }

    const mkvparser::Tracks* trackList = segment_->GetTracks();
    if (!trackList) {
        lastError_ = "no tracks in segment";
        return false;
    }

    const mkvparser::SegmentInfo* info = segment_->GetInfo();
    const TimeNs durationNs = info ? info->GetDuration() : 0;

    for (unsigned long i = 0; i < trackList->GetTracksCount(); ++i) {
        const mkvparser::Track* track = trackList->GetTrackByIndex(i);
        if (!track) continue;

        TrackInfo ti;
        ti.id = static_cast<uint32_t>(track->GetNumber());
        ti.codec = codecFromWebmId(track->GetCodecId());
        ti.durationNs = durationNs;

        if (track->GetType() == mkvparser::Track::kVideo) {
            const auto* vt = static_cast<const mkvparser::VideoTrack*>(track);
            const long long w = vt->GetWidth();
            const long long h = vt->GetHeight();
            if (w <= 0 || h <= 0 || w > 65535 || h > 65535) continue;
            ti.kind = TrackKind::Video;
            ti.width = static_cast<uint32_t>(w);
            ti.height = static_cast<uint32_t>(h);
            if (const mkvparser::Colour* c = vt->GetColour()) {
                const auto said = [](long long v) { return v > 0 && v < 256 ? uint8_t(v) : uint8_t(2); };
                ti.colour = {said(c->primaries), said(c->transfer_characteristics), said(c->matrix_coefficients), c->range == 2};
            }
            ti.rotationDegrees = rotationFromProjection(vt->GetProjection());
        } else if (track->GetType() == mkvparser::Track::kAudio) {
            const auto* at = static_cast<const mkvparser::AudioTrack*>(track);
            const double sr = at->GetSamplingRate();
            const long long ch = at->GetChannels();
            if (!(sr > 0.0) || sr > 384000.0 || ch <= 0 || ch > 32) continue;
            ti.kind = TrackKind::Audio;
            ti.sampleRate = static_cast<uint32_t>(sr);
            ti.channels = static_cast<uint32_t>(ch);
        } else {
            continue;
        }

        size_t cpSize = 0;
        const unsigned char* cp = track->GetCodecPrivate(cpSize);
        if (cp && cpSize > 0) {
            ti.codecPrivate.assign(cp, cp + cpSize);
        }

        tracks_.push_back(std::move(ti));
    }

    cluster_ = segment_->GetFirst();
    return true;
}

bool WebMDemuxer::advanceToNextBlock() {
    while (cluster_ && !cluster_->EOS()) {
        if (!blockEntry_) {
            if (cluster_->GetFirst(blockEntry_) < 0 || !blockEntry_) {
                cluster_ = segment_->GetNext(cluster_);
                continue;
            }
            blockFrameIndex_ = 0;
        }

        if (blockEntry_ && !blockEntry_->EOS()) {
            const mkvparser::Block* block = blockEntry_->GetBlock();
            if (block && blockFrameIndex_ < block->GetFrameCount()) {
                return true;
            }
        }

        // Exhausted this entry — advance.
        if (cluster_->GetNext(blockEntry_, blockEntry_) < 0 || !blockEntry_ || blockEntry_->EOS()) {
            cluster_ = segment_->GetNext(cluster_);
            blockEntry_ = nullptr;
            continue;
        }
        blockFrameIndex_ = 0;
    }
    return false;
}

bool WebMDemuxer::readPacket(MediaPacket& out) {
    if (!segment_) return false;
    if (!advanceToNextBlock()) return false;

    const mkvparser::Block* block = blockEntry_->GetBlock();
    const mkvparser::Block::Frame& frame = block->GetFrame(blockFrameIndex_);
    if (frame.len < 0 || static_cast<uint64_t>(frame.len) > 64ULL * 1024 * 1024) {
        lastError_ = "frame length out of bounds";
        return false;
    }

    auto buf = std::make_shared<std::vector<uint8_t>>(static_cast<size_t>(frame.len));
    if (frame.Read(reader_.get(), buf->data()) != 0) {
        lastError_ = "frame read failed";
        return false;
    }

    out.trackId = static_cast<uint32_t>(block->GetTrackNumber());
    out.keyframe = block->IsKey();
    out.pts = block->GetTime(cluster_);  // already ns
    out.duration = 0;
    out.data = std::move(buf);

    // Resolve codec/kind from the track list.
    for (const auto& t : tracks_) {
        if (t.id == out.trackId) {
            out.codec = t.codec;
            out.kind = t.kind;
            break;
        }
    }

    ++blockFrameIndex_;
    return true;
}

bool WebMDemuxer::seekTo(TimeNs pts) {
    if (!segment_) return false;

    // Find the first video track for cue-point lookup; fall back to any track.
    const mkvparser::Tracks* trackList = segment_->GetTracks();
    if (!trackList) return false;

    const mkvparser::Track* seekTrack = nullptr;
    for (unsigned long i = 0; i < trackList->GetTracksCount(); ++i) {
        const mkvparser::Track* t = trackList->GetTrackByIndex(i);
        if (t && t->GetType() == mkvparser::Track::kVideo) { seekTrack = t; break; }
    }
    if (!seekTrack) seekTrack = trackList->GetTrackByIndex(0);
    if (!seekTrack) return false;

    const mkvparser::Cues* cues = segment_->GetCues();
    if (cues) {
        size_t cueLoads = 0;
        while (!cues->DoneParsing() && cueLoads < 1000000) {
            cues->LoadCuePoint();
            ++cueLoads;
        }
        const mkvparser::CuePoint* cp = nullptr;
        const mkvparser::CuePoint::TrackPosition* tp = nullptr;
        if (cues->Find(pts, seekTrack, cp, tp) && cp && tp) {
            cluster_ = segment_->FindOrPreloadCluster(tp->m_pos);
            blockEntry_ = nullptr;
            blockFrameIndex_ = 0;
            return cluster_ != nullptr;
        }
    }

    // No cues — fall back to linear scan from start.
    cluster_ = segment_->GetFirst();
    blockEntry_ = nullptr;
    blockFrameIndex_ = 0;
    return true;
}

} // namespace bro::video
