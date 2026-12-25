#pragma once

#include "video/picture.h"

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace broaudio { class StreamResampler; }

namespace bro::video {

/// One picture's or one packet's worth of a stream.
struct EncodedPacket {
    std::vector<uint8_t> bytes;
    int64_t timestampUs = 0, durationUs = 0;
    bool key = false;
    int64_t discardNs = 0;   // of sound: silence at its end that was not put in
};

struct VpxSettings {
    bool vp8 = false;        // else VP9
    int width = 0, height = 0;
    double fps = 30;         // what is expected, for the bits a picture gets
    int bitrateKbps = 0;     // 0: by the size and the rate
    bool constantRate = false;
    bool realtime = true;    // else slower, and better for the same bits
    int keyEvery = 0;        // at least one key picture in so many; 0: when the encoder thinks so
};

/// VP8 or VP9 by libvpx, one packet for each picture, at the times given.
class VpxEncoder {
public:
    static std::unique_ptr<VpxEncoder> create(const VpxSettings& settings, std::string& error);
    virtual ~VpxEncoder() = default;
    /// A picture of another size is scaled to the encoder's.
    virtual bool encode(const Picture& picture, int64_t timestampUs, int64_t durationUs, bool key,
                        std::vector<EncodedPacket>& out, std::string& error) = 0;
    /// From the next picture on.
    virtual void setBitrate(int kbps) = 0;
};

struct OpusSettings {
    enum class For : uint8_t { Audio, Voip, LowDelay };
    enum class Signal : uint8_t { Any, Music, Voice };
    int rate = 48000, channels = 2;
    int bitrate = 0;          // bits a second; 0 as Opus thinks best
    bool constantRate = false;
    int packetUs = 20000;     // a multiple of 2500, up to 120000
    int complexity = -1;      // 0 to 10; -1 as Opus has it
    int lossPercent = 0;      // of packets expected to be lost
    bool repair = false;      // some of each packet again in the next, for a lost one
    bool skipSilence = false;
    For application = For::Audio;
    Signal signal = Signal::Any;
};

/// Opus, in packets of one length, from sound of any rate in one or two channels.
class OpusStream {
public:
    static std::unique_ptr<OpusStream> create(const OpusSettings& settings, std::string& error);
    /// `bitrate` in bits a second; 0 as Opus thinks best.
    static std::unique_ptr<OpusStream> create(int rate, int channels, int bitrate, std::string& error);
    virtual ~OpusStream() = default;

    /// Interleaved. The first after create() or finish() says when the sound begins.
    virtual bool put(const float* samples, size_t frames, int64_t timestampUs, std::vector<EncodedPacket>& out,
                     std::string& error) = 0;
    /// What is held back, filled up to a packet with silence.
    virtual bool finish(std::vector<EncodedPacket>& out, std::string& error) = 0;

    virtual int rate() const = 0;                   // that Opus is given
    virtual int64_t delayNs() const = 0;            // from what goes in to what a decoder gives
    virtual std::vector<uint8_t> head() const = 0;  // OpusHead (RFC 7845)
};

} // namespace bro::video
