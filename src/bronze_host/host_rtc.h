#pragma once

// WebRTC for the page: `__bro_rtc` (host_rtc.cpp), over which js/rtc.js is
// RTCPeerConnection and its family, and what its connections encode and decode
// (host_rtc_media.cpp).

#include "bronze_host/host_builder.h"
#include "net/rtc/connection.h"
#include "video/codec_session.h"

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

namespace bro::layout { class LiveSound; }

namespace bro::bronze_host {

/// `__bro_rtc`, and the classes over it: the page's.
void installRtcModule();
/// Every connection is closed, and what it played and encoded with it.
void closeRtcConnections();
/// The same for a reload: js/rtc.js, which outlives the page, forgets them too.
void resetRtcModule();

/// The sound or the pictures one transceiver receives. packet() and the rest
/// of a sink are for the network's thread, what is below them for the page's.
class RtcReceiver : public net::rtc::MediaSink {
public:
    /// How many packets there were.
    uint64_t heard() const { return heard_.load(std::memory_order_relaxed); }

protected:
    std::atomic<uint64_t> heard_{0};
};

/// Opus through a jitter buffer into 48 kHz stereo, given to the sounds that
/// play it, and to the page when it collects.
class RtcSoundReceiver final : public RtcReceiver {
public:
    RtcSoundReceiver();
    ~RtcSoundReceiver() override;
    void packet(const net::rtc::RtpCodec& codec, const net::rtc::RtpPacket& packet, net::Micros now) override;
    void tick(net::Micros now) override;
    net::Micros wake() const override;
    void stats(net::rtc::StatRow& row) const override;

    void attach(const std::shared_ptr<layout::LiveSound>& sound);
    void detach(const layout::LiveSound* sound);
    void collect(bool on);
    std::vector<float> collected();

private:
    struct Decoding;
    std::unique_ptr<Decoding> decoding_;   // the network thread's
    std::mutex mutex_;                     // guards the rest
    std::vector<std::weak_ptr<layout::LiveSound>> sounds_;
    bool collecting_ = false;
    std::vector<float> samples_;
};

/// VP8 or VP9 packets into pictures, decoded on a thread of their own. The
/// page sees the last one.
class RtcPictureReceiver final : public RtcReceiver {
public:
    explicit RtcPictureReceiver(std::function<void()> wake);
    ~RtcPictureReceiver() override;
    void packet(const net::rtc::RtpCodec& codec, const net::rtc::RtpPacket& packet, net::Micros now) override;
    void tick(net::Micros now) override;
    net::Micros wake() const override;
    bool wantsKeyFrame(net::Micros now) override;
    void stats(net::rtc::StatRow& row) const override;

    /// The last picture if the page has not had it, or `again`.
    video::PictureRef picture(bool again);

private:
    struct Shown;
    std::shared_ptr<Shown> shown_;   // the decoder's thread has it too
    std::optional<net::rtc::VideoPayload> kind_;
    std::unique_ptr<net::rtc::FrameAssembler> assembler_;
    std::unique_ptr<video::CodecSession> decoder_;
    uint64_t given_ = 0, done_ = 0;   // frames, to the decoder and by it
};

/// What one sender encodes with, on a thread of its own.
class RtcSending {
public:
    /// `codec` as the other end takes it; `bitrate` in bit/s, 0 for what the network allows.
    RtcSending(std::shared_ptr<net::rtc::MediaSender> out, const std::string& codec, int bitrate, double scaleDown);
    ~RtcSending();
    void picture(video::PictureRef picture, int64_t timestampUs);
    void sound(std::vector<float> samples, int64_t timestampUs, uint32_t rate, uint32_t channels);
    /// Once a frame. A picture that stays the same is sent again now and then:
    /// one who has just come has to see it, and it gets better.
    void tick(int64_t nowUs);

private:
    std::shared_ptr<net::rtc::MediaSender> out_;
    std::unique_ptr<video::CodecSession> encoder_;
    video::PictureRef last_;
    int64_t at_ = 0;
    size_t ahead_ = 0;   // pictures the encoder has not done
};

}  // namespace bro::bronze_host
