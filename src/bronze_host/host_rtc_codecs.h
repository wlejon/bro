#pragma once

// What a peer connection encodes and decodes, between the network's thread and
// the codecs': host_rtc_receive.cpp and host_rtc_send.cpp.

#include "embed/embed.h"
#include "net/rtc/connection.h"
#include "net/rtc/media/frame_buffer.h"
#include "net/rtc/media/frame_tap.h"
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

/// The sound or the pictures one transceiver receives. packet() and the rest
/// of a sink are for the network's thread, what is below them for the page's.
class RtcReceiver : public net::rtc::MediaSink {
public:
    /// How many packets there were.
    uint64_t heard() const { return heard_.load(std::memory_order_relaxed); }

    /// One a packet came from, and the last of them.
    struct From {
        uint32_t source = 0;
        uint32_t timestamp = 0;
        net::Micros at = 0;
    };
    /// Of late, the newest first: the senders, or those a sender mixed.
    std::vector<From> sources(bool contributing) const;
    /// How loud it is now, of 1.
    double level() const { return level_.load(std::memory_order_relaxed); }
    /// At least so long everything waits before it is played.
    void setTarget(net::Micros least) { least_.store(least, std::memory_order_relaxed); }
    /// From now on the frames go through `tap`, or null, before they are
    /// decoded. `wakeNetwork` is Connection::networkWake().
    void setTap(std::shared_ptr<net::rtc::FrameTap> tap, bool video, std::function<void()> wakeNetwork);

protected:
    void note(const net::rtc::RtpPacket& packet, net::Micros now);
    std::shared_ptr<net::rtc::FrameTap> tap() const;
    /// What came back from it since the last time.
    std::vector<net::rtc::TappedFrame> back();
    /// Whether another tap, or none, is there since the last time.
    bool tapChanged() { return tapChanged_.exchange(false); }
    /// Whether a key frame was asked for through it.
    bool keyAsked();

    std::atomic<uint64_t> heard_{0};
    std::atomic<double> level_{0};
    std::atomic<net::Micros> least_{0};

private:
    mutable std::mutex fromMutex_;
    std::vector<From> from_[2];

    struct Back {
        std::mutex mutex;
        std::vector<net::rtc::TappedFrame> frames;
        std::atomic<bool> keyAsked{false};
    };
    mutable std::mutex tapMutex_;   // of these two
    std::shared_ptr<net::rtc::FrameTap> tap_;
    std::shared_ptr<Back> back_;
    std::atomic<bool> tapChanged_{false};
};

/// Opus into 48 kHz stereo without a gap (broaudio/voice_playout.h), 10 ms at a
/// time, given to the sounds that play it, and to the page when it collects.
class RtcSoundReceiver final : public RtcReceiver {
public:
    RtcSoundReceiver();
    ~RtcSoundReceiver() override;
    void packet(const net::rtc::RtpCodec& codec, const net::rtc::RtpPacket& packet, net::Micros now) override;
    void tick(net::Micros now) override;
    net::Micros wake() const override;
    void stats(net::rtc::StatRow& row) const override;
    std::optional<net::rtc::StatRow> playout() const override;
    std::optional<Timing> timing() const override;
    void waitLonger(net::Micros extra) override;

    void attach(const std::shared_ptr<layout::LiveSound>& sound);
    void detach(const layout::LiveSound* sound);
    void collect(bool on);
    std::vector<float> collected();

private:
    void play(uint16_t sequence, uint32_t timestamp, net::rtc::ByteView opus, net::Micros now);

    struct Decoding;
    std::unique_ptr<Decoding> decoding_;   // the network thread's
    mutable std::mutex mutex_;             // guards the rest
    std::vector<std::weak_ptr<layout::LiveSound>> sounds_;
    bool collecting_ = false;
    std::vector<float> samples_;
};

/// VP8, VP9, H.264 or AV1 packets into pictures, decoded on a thread of their own. The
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
    std::optional<Timing> timing() const override;
    void waitLonger(net::Micros extra) override;

    /// The last picture if the page has not had it, or `again`.
    video::PictureRef picture(bool again);

private:
    void toTap(net::rtc::FrameTap& tap, net::rtc::WholePicture whole, net::Micros now);
    void decode(net::rtc::ByteBuffer bytes, uint32_t timestamp, bool key);

    struct Shown;
    std::shared_ptr<Shown> shown_;   // the decoder's thread has it too
    std::optional<net::rtc::VideoPayload> kind_;
    std::unique_ptr<net::rtc::FrameBuffer> buffer_;
    std::unique_ptr<video::CodecSession> decoder_;
    uint64_t given_ = 0, done_ = 0;   // pictures, to the decoder and by it
    net::Micros extra_ = 0;     // asked for by waitLonger()
    net::Micros applied_ = 0;   // what the buffer was told
    // For a tap: of the last packet, the size the last key frame said, and
    // whether one that did not come back has the decoder wait for the next.
    uint32_t ssrc_ = 0;
    uint8_t payloadType_ = 0;
    std::vector<uint32_t> csrcs_;
    int width_ = 0, height_ = 0;
    bool missed_ = false;
};

/// What one sender encodes with, on a thread of its own.
/// Sound on its way to an encoder from the thread it is made on.
class RtcHearing {
public:
    explicit RtcHearing(video::CodecSession& to) : to_(&to) {}
    /// Interleaved, up to now.
    void put(const float* samples, int frames, int channels, int rate);
    void enable(bool on) { enabled_.store(on, std::memory_order_relaxed); }
    /// What the sender's clock says now, in microseconds.
    void begin(int64_t nowUs);
    /// There is no encoder after it.
    void end();

private:
    std::mutex mutex_;
    video::CodecSession* to_;
    std::atomic<bool> enabled_{true};
    int64_t ahead_ = 0;   // that clock less this machine's
};

class RtcSending {
public:
    /// `codec` as the other end takes it.
    RtcSending(std::shared_ptr<net::rtc::MediaSender> out, const std::string& codec,
               std::vector<net::rtc::EncodingSettings> encodings);
    ~RtcSending();
    /// Other rates, sizes and priorities, as it goes on.
    void change(std::vector<net::rtc::EncodingSettings> encodings);
    void picture(video::PictureRef picture, int64_t timestampUs);
    void sound(std::vector<float> samples, int64_t timestampUs, uint32_t rate, uint32_t channels);
    /// The way in for who makes the sound on a thread of its own.
    const std::shared_ptr<RtcHearing>& hearing() const { return hearing_; }
    /// Once a frame. A picture that stays the same is sent again now and then:
    /// one who has just come has to see it, and it gets better.
    void tick(int64_t nowUs);

private:
    std::shared_ptr<net::rtc::MediaSender> out_;
    std::unique_ptr<video::CodecSession> encoder_;
    std::shared_ptr<RtcHearing> hearing_;
    video::PictureRef last_;
    int64_t at_ = 0;
    size_t ahead_ = 0;   // pictures the encoder has not done
};

/// Given up by whoever closes first, the page or the connection.
using RtcSendingRef = std::shared_ptr<std::unique_ptr<RtcSending>>;
void installRtcSendingClass();
bronze::Value makeRtcSending(RtcSendingRef sending);
std::vector<net::rtc::EncodingSettings> encodingsOf(bronze::Value list);

}  // namespace bro::bronze_host
