#pragma once

// A container's packets of H.264 and H.265 as the NAL units a CodecStream takes,
// and what a hardware decoder makes of them (NV12, or P010 and its like) as the
// I420 a VideoFrame is.

#include "video/bitstream.h"
#include "video/coded_picture.h"
#include "video/video_decoder.h"

#include <cstdint>
#include <cstring>
#include <span>
#include <vector>

namespace bro::video {

class PacketUnits {
public:
    /// MP4's avcC or hvcC: its parameter sets go to `stream`, and packets have
    /// their units' lengths before them. Without one they have start codes.
    bool configure(Codec codec, std::span<const uint8_t> c, CodecStream& stream) {
        if (c.empty()) return true;
        const auto units = [&](size_t& at, int count) {
            for (int i = 0; i < count; ++i) {
                if (at + 2 > c.size()) return false;
                const size_t n = size_t(c[at]) << 8 | c[at + 1];
                at += 2;
                if (n == 0 || at + n > c.size()) return false;
                stream.nal(c.subspan(at, n), 0);
                at += n;
            }
            return true;
        };
        if (codec == Codec::H264) {   // avcC
            if (c.size() < 7 || c[0] != 1) return false;
            lengthSize_ = (c[4] & 3) + 1;
            size_t at = 6;
            if (!units(at, c[5] & 31) || at >= c.size()) return false;
            const int pps = c[at++];
            return units(at, pps);
        }
        if (c.size() < 23 || c[0] != 1) return false;   // hvcC
        lengthSize_ = (c[21] & 3) + 1;
        size_t at = 23;
        for (int i = 0; i < c[22]; ++i) {
            if (at + 3 > c.size()) return false;
            const int count = c[at + 1] << 8 | c[at + 2];
            at += 3;
            if (!units(at, count)) return false;
        }
        return true;
    }

    /// One packet, a whole picture. False when some of it could not be decoded.
    bool feed(const MediaPacket& packet, CodecStream& stream) const {
        bool ok = true;
        const auto each = [&](std::span<const uint8_t> unit) { ok = stream.nal(unit, packet.pts) && ok; };
        if (lengthSize_) eachNalSized(*packet.data, lengthSize_, each);
        else eachNalAnnexB(*packet.data, each);
        return stream.endPicture() && ok;
    }

private:
    int lengthSize_ = 0;
};

/// A picture of two planes, the second with U and V side by side. Of more than
/// eight bits, a sample's are the high ones of two bytes. Strides are in bytes.
struct SemiPlanar {
    const uint8_t* luma = nullptr;
    size_t lumaStride = 0;
    const uint8_t* chroma = nullptr;
    size_t chromaStride = 0;
    int width = 0, height = 0;
};

/// `out` with that picture's samples, kept in `planes`; `colour` has been said.
inline void toI420(const SemiPlanar& in, std::vector<uint8_t>& planes, VideoFrame& out) {
    const size_t w = size_t(in.width), h = size_t(in.height), cw = (w + 1) / 2, ch = (h + 1) / 2, b = size_t(out.colour.bytes());
    planes.resize((w * h + cw * ch * 2) * b);
    uint8_t* const y = planes.data();
    uint8_t* const u = y + w * h * b;
    uint8_t* const v = u + cw * ch * b;
    const auto take = [&]<class S>(S, int unused) {
        for (size_t row = 0; row < h; ++row) {
            const S* const from = reinterpret_cast<const S*>(in.luma + row * in.lumaStride);
            S* const to = reinterpret_cast<S*>(y) + row * w;
            if (unused == 0) std::memcpy(to, from, w * b);
            else for (size_t i = 0; i < w; ++i) to[i] = S(from[i] >> unused);
        }
        for (size_t row = 0; row < ch; ++row) {
            const S* const from = reinterpret_cast<const S*>(in.chroma + row * in.chromaStride);
            S* const toU = reinterpret_cast<S*>(u) + row * cw;
            S* const toV = reinterpret_cast<S*>(v) + row * cw;
            for (size_t i = 0; i < cw; ++i) {
                toU[i] = S(from[i * 2] >> unused);
                toV[i] = S(from[i * 2 + 1] >> unused);
            }
        }
    };
    if (b == 1) take(uint8_t{}, 0);
    else take(uint16_t{}, 16 - out.colour.depth);
    out.width = uint32_t(w);
    out.height = uint32_t(h);
    out.y = y;
    out.u = u;
    out.v = v;
    out.strideY = int(w * b);
    out.strideU = out.strideV = int(cw * b);
    out.storage.reset();
}

} // namespace bro::video
