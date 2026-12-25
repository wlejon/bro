// VP9 on the device (VK_KHR_video_decode_vp9): each frame's header as Vulkan
// takes it, and the eight frames later ones are made from.

#include "video/hw/stream.h"

#include "render/vulkan_context.h"
#include "util/log.h"
#include "video/hw/session.h"
#include "video/hw/vp9_headers.h"
#include "video/video_decoder.h"

#include <algorithm>

namespace bro::video::hw {

#ifdef VK_KHR_video_decode_vp9

namespace {

constexpr int kPlaces = STD_VIDEO_VP9_NUM_REF_FRAMES;

class Vp9Stream final : public Stream {
public:
    Vp9Stream(const Device& device, const PictureColour& container) : device_(device), container_(container) {}

    bool decode(std::span<const uint8_t> packet, TimeNs pts) override {
        std::shared_ptr<render::DevicePlanes> shown;
        for (const auto& frame : framesOf(packet))
            if (!decodeFrame(frame, shown)) return false;
        // Of several shown in one packet (layers of one picture) the last is it.
        if (shown) showing.push_back({std::move(shown), pts});
        return true;
    }

    void flush() override {
        for (int i = 0; i < kPlaces; ++i) forget(i);
        headers_.reset();
        showing.clear();
        needsKey_ = false;
    }

    bool needsKeyframe() const override { return needsKey_; }

private:
    struct Kept {
        int slot = -1;
        std::shared_ptr<render::DevicePlanes> picture;
    };

    void forget(int place) {
        kept_[place] = {};
        sizes_[place] = {};
    }

    int freeSlot() const {
        for (int slot = 0; slot < kSlots; ++slot)
            if (std::none_of(std::begin(kept_), std::end(kept_), [&](const Kept& k) { return k.slot == slot; })) return slot;
        return -1;
    }

    bool openSession(const Vp9Frame& f) {
        session_.reset();
        profile_ = {VK_STRUCTURE_TYPE_VIDEO_DECODE_VP9_PROFILE_INFO_KHR};
        profile_.stdProfile = f.picture.profile;
        VkVideoDecodeVP9CapabilitiesKHR capabilities{VK_STRUCTURE_TYPE_VIDEO_DECODE_VP9_CAPABILITIES_KHR};
        SessionWants wants;
        wants.codec = VK_VIDEO_CODEC_OPERATION_DECODE_VP9_BIT_KHR;
        wants.profile = &profile_;
        wants.capabilities = &capabilities;
        wants.width = f.size.width;
        wants.height = f.size.height;
        wants.depth = f.color.BitDepth;
        wants.references = STD_VIDEO_VP9_REFS_PER_FRAME;
        session_ = Session::open(*device_.vulkan, device_.pictures, wants);
        return session_ != nullptr;
    }

    bool decodeFrame(std::span<const uint8_t> bytes, std::shared_ptr<render::DevicePlanes>& shown) {
        Vp9Frame f;
        const Vp9Headers::Result result = headers_.read(bytes, sizes_, f);
        if (result == Vp9Headers::Result::Broken) return false;
        if (result == Vp9Headers::Result::Missing) {
            for (int i = 0; i < kPlaces; ++i)
                if (f.picture.refresh_frame_flags >> i & 1) forget(i);
            needsKey_ = true;
            return true;
        }
        if (f.showExisting) {
            shown = kept_[f.existing].picture;
            return shown != nullptr;
        }
        if (f.picture.profile == STD_VIDEO_VP9_PROFILE_1 || f.picture.profile == STD_VIDEO_VP9_PROFILE_3 || f.color.BitDepth > 10) {
            LOG_INFO("video: VP9 of profile %d, %d bits is left to the CPU", int(f.picture.profile), int(f.color.BitDepth));
            return false;
        }
        if (!session_ || session_->depth() != f.color.BitDepth || !session_->takes(f.size.width, f.size.height)) {
            // Only a frame that needs no other can go to another session.
            if (session_ && !f.key()) return false;
            for (int i = 0; i < kPlaces; ++i) forget(i);
            if (!openSession(f)) return false;
        }

        CodedFrame coded;
        coded.bytes = bytes;
        coded.width = f.size.width;
        coded.height = f.size.height;
        coded.colour = yuvColourOf(headers_.colour(), container_, coded.width, coded.height, f.color.BitDepth);
        VkVideoDecodeVP9PictureInfoKHR picture{VK_STRUCTURE_TYPE_VIDEO_DECODE_VP9_PICTURE_INFO_KHR};
        for (int i = 0; i < int(STD_VIDEO_VP9_REFS_PER_FRAME); ++i) {
            picture.referenceNameSlotIndices[i] = -1;
            if (f.intra()) continue;
            const int slot = kept_[f.references[i]].slot;
            picture.referenceNameSlotIndices[i] = slot;
            if (std::none_of(coded.references.begin(), coded.references.end(), [&](const SlotPicture& p) { return p.slot == slot; }))
                coded.references.push_back({slot, nullptr});
        }
        coded.into.slot = freeSlot();
        f.link();
        picture.pStdPictureInfo = &f.picture;
        picture.uncompressedHeaderOffset = 0;
        picture.compressedHeaderOffset = f.headerBytes;
        picture.tilesOffset = f.headerBytes + f.compressedBytes;
        coded.next = &picture;

        Kept made;
        made.slot = coded.into.slot;
        // One not shown now can be later, by any header that says so.
        coded.shown = f.picture.flags.show_frame || f.picture.refresh_frame_flags;
        if (!session_->decode(coded, made.picture)) return false;
        for (int i = 0; i < kPlaces; ++i) {
            if (!(f.picture.refresh_frame_flags >> i & 1)) continue;
            kept_[i] = made;
            sizes_[i] = f.size;
        }
        if (f.key()) needsKey_ = false;
        if (f.picture.flags.show_frame) shown = made.picture;
        return true;
    }

    const Device device_;
    const PictureColour container_;
    Vp9Headers headers_;
    VkVideoDecodeVP9ProfileInfoKHR profile_{};   // the session's
    std::unique_ptr<Session> session_;
    Kept kept_[kPlaces];
    Vp9Size sizes_[kPlaces];
    bool needsKey_ = false;
};

} // namespace

std::unique_ptr<Stream> createVp9Stream(const Device& device, const PictureColour& container) {
    return std::make_unique<Vp9Stream>(device, container);
}

#else

std::unique_ptr<Stream> createVp9Stream(const Device&, const PictureColour&) { return nullptr; }

#endif

} // namespace bro::video::hw
