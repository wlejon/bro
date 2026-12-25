#pragma once
// Encoded frames on their way through somebody else's hands: out of a sender
// before they are packets, or out of a receiver before they are decoded, to a
// thread that may change them, and back in (RTCRtpScriptTransform).
//
// Each frame goes back once and in order. One that does not come back by the
// time a later one does is left out. While nobody takes them only the newest
// are kept.

#include "net/rtc/media/media_types.h"
#include "net/rtc/media/video_descriptor.h"

#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <mutex>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace bro::net::rtc {

struct TappedFrame {
    uint64_t id = 0;     // the tap's
    EncodedFrame frame;  // (of a received one: codec, bytes, key and layers)
    uint32_t ssrc = 0, timestamp = 0;
    uint8_t payloadType = 0;
    std::vector<uint32_t> csrcs;
    std::optional<uint16_t> sequence;            // of received sound
    std::optional<uint16_t> number;              // of a picture, in 15 bits
    std::optional<std::vector<uint16_t>> needs;  // the pictures it needs, where that is known
    int width = 0, height = 0;
    Micros at = 0;       // when it came to the tap
    bool gap = false;    // one before it was left out
};

class FrameTap {
public:
    enum class Side : uint8_t { None, Sender, Receiver };
    using Write = std::function<void(TappedFrame)>;
    /// Has the sender make a whole picture of the encoding called so, or of the
    /// first without a name, or a receiver ask for one. The encoding's index,
    /// or nothing when there is none of that name.
    using AskKey = std::function<std::optional<uint8_t>(const std::optional<std::string>& rid)>;

    // --- Whose frames they are ---

    /// The two are called on the taker's thread, with the tap locked.
    void attach(Side side, bool video, Write write, AskKey askKey);
    /// Nothing is taken or written from now on. side() stays what it was.
    void detach();
    void put(TappedFrame frame);

    // --- Who takes them ---

    /// `wake` is called, on any thread, when there is something to take.
    void setWake(std::function<void()> wake);
    std::optional<TappedFrame> take();
    /// False for one that is not to be had back any more.
    bool write(uint64_t id, ByteBuffer bytes);
    std::optional<uint8_t> askKey(const std::optional<std::string>& rid);

    Side side() const;
    bool video() const;
    bool attached() const;

private:
    static constexpr size_t kMostWaiting = 100;
    static constexpr size_t kMostTaken = 4096;

    mutable std::mutex mutex_;
    Side side_ = Side::None;
    bool video_ = false;
    Write write_;
    AskKey askKey_;
    std::function<void()> wake_;
    uint64_t last_ = 0;
    std::deque<TappedFrame> waiting_;
    std::deque<TappedFrame> taken_;  // without their bytes
};

/// The width and height a key frame says it has, of its lowest layer.
std::optional<std::pair<int, int>> keyFrameSize(VideoPayload kind, ByteView frame);

}  // namespace bro::net::rtc
