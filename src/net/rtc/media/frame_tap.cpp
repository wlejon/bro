#include "net/rtc/media/frame_tap.h"

#include <algorithm>
#include <iterator>
#include <utility>

namespace bro::net::rtc {

void FrameTap::attach(Side side, bool video, Write write, AskKey askKey) {
    const std::lock_guard<std::mutex> lock(mutex_);
    side_ = side;
    video_ = video;
    write_ = std::move(write);
    askKey_ = std::move(askKey);
}

void FrameTap::detach() {
    const std::lock_guard<std::mutex> lock(mutex_);
    write_ = nullptr;
    askKey_ = nullptr;
    waiting_.clear();
    taken_.clear();
}

void FrameTap::put(TappedFrame frame) {
    std::function<void()> wake;
    {
        const std::lock_guard<std::mutex> lock(mutex_);
        if (!write_) return;
        frame.id = ++last_;
        waiting_.push_back(std::move(frame));
        if (waiting_.size() > kMostWaiting) {
            waiting_.pop_front();
            waiting_.front().gap = true;
        }
        wake = wake_;
    }
    if (wake) wake();
}

void FrameTap::setWake(std::function<void()> wake) {
    const std::lock_guard<std::mutex> lock(mutex_);
    wake_ = std::move(wake);
}

std::optional<TappedFrame> FrameTap::take() {
    const std::lock_guard<std::mutex> lock(mutex_);
    if (waiting_.empty()) return std::nullopt;
    TappedFrame out = std::move(waiting_.front());
    waiting_.pop_front();
    ByteBuffer bytes = std::move(out.frame.bytes);
    out.frame.bytes.clear();
    taken_.push_back(out);
    if (taken_.size() > kMostTaken) {
        taken_.pop_front();
        taken_.front().gap = true;
    }
    out.frame.bytes = std::move(bytes);
    return out;
}

bool FrameTap::write(uint64_t id, ByteBuffer bytes) {
    const std::lock_guard<std::mutex> lock(mutex_);
    const auto it = std::find_if(taken_.begin(), taken_.end(), [id](const TappedFrame& f) { return f.id == id; });
    if (it == taken_.end() || !write_) return false;
    TappedFrame frame = std::move(*it);
    frame.gap = frame.gap || it != taken_.begin();
    frame.frame.bytes = std::move(bytes);
    taken_.erase(taken_.begin(), std::next(it));
    write_(std::move(frame));
    return true;
}

std::optional<uint8_t> FrameTap::askKey(const std::optional<std::string>& rid) {
    const std::lock_guard<std::mutex> lock(mutex_);
    return askKey_ ? askKey_(rid) : std::nullopt;
}

FrameTap::Side FrameTap::side() const {
    const std::lock_guard<std::mutex> lock(mutex_);
    return side_;
}

bool FrameTap::video() const {
    const std::lock_guard<std::mutex> lock(mutex_);
    return video_;
}

bool FrameTap::attached() const {
    const std::lock_guard<std::mutex> lock(mutex_);
    return write_ != nullptr;
}

namespace {

/// Bits, the highest of each byte first; zeros past the end.
class Bits {
public:
    explicit Bits(ByteView bytes) : bytes_(bytes) {}
    uint32_t take(int count) {
        uint32_t v = 0;
        for (; count > 0; --count, ++at_) {
            const uint32_t bit = at_ / 8 < bytes_.size() ? bytes_[at_ / 8] >> (7 - at_ % 8) & 1u : 0u;
            v = v << 1 | bit;
        }
        return v;
    }
    bool past() const { return at_ > bytes_.size() * 8; }

private:
    ByteView bytes_;
    size_t at_ = 0;
};

}  // namespace

std::optional<std::pair<int, int>> keyFrameSize(VideoPayload kind, ByteView frame) {
    if (kind == VideoPayload::Vp8) {
        if (frame.size() < 10 || (frame[0] & 1) != 0) return std::nullopt;
        if (frame[3] != 0x9D || frame[4] != 0x01 || frame[5] != 0x2A) return std::nullopt;
        return std::pair<int, int>((frame[6] | frame[7] << 8) & 0x3FFF, (frame[8] | frame[9] << 8) & 0x3FFF);
    }
    Bits b(frame);
    if (b.take(2) != 2) return std::nullopt;
    const uint32_t low = b.take(1), high = b.take(1), profile = high << 1 | low;
    if (profile == 3) b.take(1);
    if (b.take(1) != 0 || b.take(1) != 0) return std::nullopt;  // one that is shown again, or no key frame
    b.take(2);
    if (b.take(24) != 0x498342) return std::nullopt;
    if (profile >= 2) b.take(1);
    const bool rgb = b.take(3) == 7, sampled = (profile & 1) != 0;
    if (!rgb) b.take(1);
    if (sampled) b.take(rgb ? 1 : 3);
    const int width = static_cast<int>(b.take(16)) + 1, height = static_cast<int>(b.take(16)) + 1;
    if (b.past()) return std::nullopt;
    return std::pair<int, int>(width, height);
}

}  // namespace bro::net::rtc
