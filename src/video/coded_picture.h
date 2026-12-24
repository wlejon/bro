#pragma once

// What a codec's stream says to do, for the device that decodes it: the
// parameters its pictures share, each picture with the ones it is made from,
// and the order they are shown in. The streams (h264_stream, h265_stream) read
// the headers and keep the decoded picture buffer's books; vulkan_decoder and
// videotoolbox_decoder do the decoding.

#include "video/media_source.h"

#include <vulkan/vulkan.h>

#include <cstdint>
#include <memory>
#include <span>
#include <vector>

namespace bro::video {

/// How a picture's numbers are colours.
struct SequenceInfo {
    VkVideoCodecOperationFlagBitsKHR codec{};
    const void* profileNext = nullptr;        // VkVideoDecodeH264ProfileInfoKHR and the like
    int codedWidth = 0, codedHeight = 0;
    int cropX = 0, cropY = 0, width = 0, height = 0;   // what of it is shown
    int bitDepth = 8;
    int slots = 1;        // pictures the decoder keeps at once, the one being made among them
    int references = 0;   // pictures one picture is made from, at most
    PictureColour colour;
};

struct ReferencePicture {
    int slot = -1;
    const void* next = nullptr;   // VkVideoDecodeH264DpbSlotInfoKHR and the like
};

struct CodedPicture {
    TimeNs pts = 0;
    std::vector<uint8_t> bytes;                // its slices, each behind a start code
    const void* next = nullptr;                // VkVideoDecodeH264PictureInfoKHR and the like
    ReferencePicture into;                     // the slot it is decoded into
    std::vector<ReferencePicture> references;
};

struct ParameterSets {
    const void* next = nullptr;                       // all there are, as VkVideoDecodeH264SessionParametersCreateInfoKHR and the like
    std::vector<std::span<const uint8_t>> units;      // the sequence's own NAL units: H.265's VPS, the SPS, its PPSs
};

/// Where a stream sends its pictures. A picture's `id` is its own until shown or dropped.
class PictureSink {
public:
    virtual ~PictureSink() = default;
    /// Everything from here on has these parameters. False: it cannot be decoded.
    virtual bool begin(const SequenceInfo& info) = 0;
    /// The parameter sets have changed.
    virtual bool parameters(const ParameterSets& sets) = 0;
    /// False when the device could not.
    virtual bool decode(const CodedPicture& picture, uint64_t id) = 0;
    virtual void show(uint64_t id) = 0;
    virtual void drop(uint64_t id) = 0;
};

class CodecStream {
public:
    virtual ~CodecStream() = default;
    /// One NAL unit, without its start code.
    virtual bool nal(std::span<const uint8_t> unit, TimeNs pts) = 0;
    /// No more of the picture is coming.
    virtual bool endPicture() = 0;
    /// Show everything held for its order.
    virtual void drain() = 0;
    /// Forget everything but the parameter sets: the stream goes on elsewhere, at a key picture.
    virtual void reset() = 0;
    /// The last units could not be decoded, and nothing can until a key picture.
    virtual bool needsKeyframe() const = 0;
};

std::unique_ptr<CodecStream> createH264Stream(PictureSink& sink);
std::unique_ptr<CodecStream> createH265Stream(PictureSink& sink);

/// Pictures waiting to be shown, lowest order count first.
class ShowOrder {
public:
    struct Waiting {
        int32_t order;
        uint64_t id;
        int passed = 0;   // pictures that came since, to be shown before it
    };
    void add(int32_t order, uint64_t id) {
        for (Waiting& w : waiting_) w.passed += w.order > order;
        waiting_.push_back({order, id});
    }
    void showFirst(PictureSink& sink) {
        size_t first = 0;
        for (size_t i = 1; i < waiting_.size(); ++i)
            if (waiting_[i].order < waiting_[first].order) first = i;
        sink.show(waiting_[first].id);
        waiting_.erase(waiting_.begin() + std::ptrdiff_t(first));
    }
    /// Shows the first ones until no more than `keep` wait.
    void showDownTo(size_t keep, PictureSink& sink) {
        while (waiting_.size() > keep) showFirst(sink);
    }
    const std::vector<Waiting>& waiting() const { return waiting_; }
    void dropAll(PictureSink& sink) {
        for (const Waiting& w : waiting_) sink.drop(w.id);
        waiting_.clear();
    }

private:
    std::vector<Waiting> waiting_;
};

} // namespace bro::video
