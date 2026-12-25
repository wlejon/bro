// AV1 on the device (VK_KHR_video_decode_av1): each frame's headers as Vulkan
// takes them, and the eight frames later ones are made from.

#include "video/hw/stream.h"

#include "render/vulkan_context.h"
#include "util/log.h"
#include "video/hw/av1_headers.h"
#include "video/hw/session.h"
#include "video/video_decoder.h"

#include <algorithm>

namespace bro::video::hw {

#ifdef VK_KHR_video_decode_av1

namespace {

constexpr int kPlaces = STD_VIDEO_AV1_NUM_REF_FRAMES;

class Av1Stream final : public Stream {
public:
    Av1Stream(const Device& device, std::span<const uint8_t> configuration, const PictureColour& container)
        : device_(device), container_(container), shiftedHints_(shiftsHints(*device.vulkan)) {
        // av1C: four bytes, then the sequence header's OBU.
        if (configuration.size() <= 4 || configuration[0] != 0x81) return;
        const auto units = configuration.subspan(4);
        size_t at = 0;
        for (Obu obu; nextObu(units, at, obu);)
            if (obu.type == Obu::Sequence) takeSequence(units.subspan(obu.payloadAt, obu.end - obu.payloadAt));
    }

    bool decode(std::span<const uint8_t> packet, TimeNs pts) override {
        begun_ = false;
        size_t at = 0;
        Obu obu;
        while (nextObu(packet, at, obu)) {
            const auto payload = packet.subspan(obu.payloadAt, obu.end - obu.payloadAt);
            if (obu.type == Obu::Sequence) {
                if (!takeSequence(payload)) return false;
                continue;
            }
            if (!sequence_) {
                if (obu.type == Obu::Frame || obu.type == Obu::FrameHeader) needsKey_ = true;
                continue;
            }
            const int layers = sequence_->points.front().idc;
            if (obu.type != Obu::TemporalDelimiter && layers && obu.extended && !((layers >> obu.temporal & 1) && (layers >> (obu.spatial + 8) & 1)))
                continue;
            switch (obu.type) {
                case Obu::Frame:
                case Obu::FrameHeader:
                    if (begun_) break;   // said again
                    if (!frameHeader(obu, payload, pts)) return false;
                    if (obu.type == Obu::Frame && begun_ && !tileGroup(packet, obu.payloadAt + (frame_.bits + 7) / 8, obu.end, pts)) return false;
                    break;
                case Obu::TileGroup:
                    if (begun_ && !tileGroup(packet, obu.payloadAt, obu.end, pts)) return false;
                    break;
                case Obu::TileList: return false;
                default: break;
            }
        }
        return at >= packet.size() && !begun_;
    }

    void flush() override {
        for (int i = 0; i < kPlaces; ++i) forget(i);
        showing.clear();
        needsKey_ = false;
    }

    bool needsKeyframe() const override { return needsKey_; }

private:
    // What a place holds, besides what headers read of it.
    struct Kept {
        int slot = -1;
        std::shared_ptr<render::DevicePlanes> picture;   // of a frame shown, or that can be later
    };

    // NVIDIA's first drivers with AV1 want order hints from LAST on, not from the frame itself.
    static bool shiftsHints(const render::VulkanContext& vulkan) {
        VkPhysicalDeviceDriverProperties driver{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DRIVER_PROPERTIES};
        VkPhysicalDeviceProperties2 properties{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, &driver};
        vkGetPhysicalDeviceProperties2(vulkan.physicalDevice(), &properties);
        const VkConformanceVersion& v = driver.conformanceVersion;
        return driver.driverID == VK_DRIVER_ID_NVIDIA_PROPRIETARY && v.major == 1 && v.minor == 3 && v.subminor == 8 && v.patch < 3;
    }

    void forget(int place) {
        references_[place] = {};
        kept_[place] = {};
    }

    // False: not for the device.
    bool takeSequence(std::span<const uint8_t> payload) {
        size_t n = payload.size();   // of what trails it, zeros can differ
        while (n && payload[n - 1] == 0) --n;
        const auto bytes = payload.first(n);
        if (sequence_ && std::equal(bytes.begin(), bytes.end(), sequenceBytes_.begin(), sequenceBytes_.end())) return true;
        auto s = std::make_unique<Av1Sequence>();
        if (!readSequence(payload, *s)) return false;
        const int spatial = s->points.front().idc >> 8;
        if (s->header.seq_profile != STD_VIDEO_AV1_PROFILE_MAIN || s->color.flags.mono_chrome || s->color.BitDepth > 10 || (spatial & (spatial - 1))) {
            LOG_INFO("video: AV1 of profile %d, %d bits%s is left to the CPU", int(s->header.seq_profile), int(s->color.BitDepth),
                     s->color.flags.mono_chrome ? ", grey" : "");
            return false;
        }
        sequence_ = std::move(s);
        sequenceBytes_.assign(bytes.begin(), bytes.end());
        session_.reset();   // its parameters are the old one's
        for (int i = 0; i < kPlaces; ++i) forget(i);
        return true;
    }

    bool openSession() {
        const Av1Sequence& s = *sequence_;
        const StdVideoAV1SequenceHeader header = s.linked();
        const bool grain = header.flags.film_grain_params_present;
        profile_ = {VK_STRUCTURE_TYPE_VIDEO_DECODE_AV1_PROFILE_INFO_KHR};
        profile_.stdProfile = header.seq_profile;
        profile_.filmGrainSupport = grain;
        VkVideoDecodeAV1CapabilitiesKHR capabilities{VK_STRUCTURE_TYPE_VIDEO_DECODE_AV1_CAPABILITIES_KHR};
        VkVideoDecodeAV1SessionParametersCreateInfoKHR parameters{VK_STRUCTURE_TYPE_VIDEO_DECODE_AV1_SESSION_PARAMETERS_CREATE_INFO_KHR};
        parameters.pStdSequenceHeader = &header;
        SessionWants wants;
        wants.codec = VK_VIDEO_CODEC_OPERATION_DECODE_AV1_BIT_KHR;
        wants.profile = &profile_;
        wants.capabilities = &capabilities;
        wants.parameters = &parameters;
        wants.width = s.width();
        wants.height = s.height();
        wants.depth = s.color.BitDepth;
        wants.references = STD_VIDEO_AV1_REFS_PER_FRAME;
        wants.grain = grain;
        session_ = Session::open(*device_.vulkan, device_.pictures, wants);
        return session_ != nullptr;
    }

    bool frameHeader(const Obu& obu, std::span<const uint8_t> payload, TimeNs pts) {
        const HeaderResult result = readFrameHeader(payload, obu, *sequence_, references_, frame_);
        if (result == HeaderResult::Broken) return false;
        if (result == HeaderResult::Missing) {
            for (int i = 0; i < kPlaces; ++i)
                if (frame_.picture.refresh_frame_flags >> i & 1) forget(i);
            needsKey_ = true;
            return true;
        }
        if (frame_.showExisting) return showAgain(frame_.existing, pts);
        headerAt_ = obu.at;
        tiles_ = {};
        begun_ = true;
        return true;
    }

    bool showAgain(int place, TimeNs pts) {
        const Kept shown = kept_[place];
        if (!shown.picture) return false;
        showing.push_back({shown.picture, pts});
        if (references_[place].frameType != STD_VIDEO_AV1_FRAME_TYPE_KEY) return true;
        // A key frame shown late starts the stream over from itself.
        const Av1Reference key = references_[place];
        for (int i = 0; i < kPlaces; ++i) {
            references_[i] = key;
            kept_[i] = shown;
        }
        needsKey_ = false;
        return true;
    }

    bool tileGroup(std::span<const uint8_t> packet, size_t at, size_t end, TimeNs pts) {
        if (!readTileGroup(packet, at, end, frame_, tiles_)) return false;
        if (int(tiles_.offsets.size()) < frame_.tileCount()) return true;
        begun_ = false;
        return decodeFrame(packet.subspan(headerAt_, end - headerAt_), pts);
    }

    void hints(const uint8_t (&from)[kPlaces], uint8_t (&to)[kPlaces]) const {
        for (int name = 0; name < kPlaces; ++name) to[name] = 0;
        for (int name = shiftedHints_ ? 1 : 0; name < kPlaces; ++name) to[shiftedHints_ ? name - 1 : name] = from[name];
    }

    StdVideoDecodeAV1ReferenceInfo described(const Av1Reference& r) const {
        StdVideoDecodeAV1ReferenceInfo info{};
        info.flags.disable_frame_end_update_cdf = r.keepsCdfs;
        info.flags.segmentation_enabled = r.segmented;
        info.frame_type = r.frameType;
        info.RefFrameSignBias = r.signBias;
        info.OrderHint = r.orderHint;
        hints(r.orderHints, info.SavedOrderHints);
        return info;
    }

    int freeSlot() const {
        for (int slot = 0; slot < kSlots; ++slot)
            if (std::none_of(std::begin(kept_), std::end(kept_), [&](const Kept& k) { return k.slot == slot; })) return slot;
        return -1;
    }

    bool decodeFrame(std::span<const uint8_t> bytes, TimeNs pts) {
        if (!session_ && !openSession()) return false;
        const Av1Sequence& s = *sequence_;
        const Av1Reference left = frame_.reference();
        const uint8_t refresh = frame_.picture.refresh_frame_flags;

        CodedFrame coded;
        coded.bytes = bytes;
        coded.width = frame_.upscaledWidth;
        coded.height = frame_.height;
        coded.grain = frame_.picture.flags.apply_grain;
        coded.shown = frame_.show || frame_.showable;
        coded.colour = yuvColourOf(s.colour(), container_, coded.width, coded.height, s.color.BitDepth);

        // The frames it is made from, each slot once however many names it goes by.
        StdVideoDecodeAV1ReferenceInfo infos[kSlots];
        VkVideoDecodeAV1DpbSlotInfoKHR slots[kSlots];
        int n = 0;
        const auto describe = [&](int slot, const Av1Reference& r) {
            infos[n] = described(r);
            slots[n] = {VK_STRUCTURE_TYPE_VIDEO_DECODE_AV1_DPB_SLOT_INFO_KHR, nullptr, &infos[n]};
            return SlotPicture{slot, &slots[n++]};
        };
        VkVideoDecodeAV1PictureInfoKHR picture{VK_STRUCTURE_TYPE_VIDEO_DECODE_AV1_PICTURE_INFO_KHR};
        for (int i = 0; i < int(STD_VIDEO_AV1_REFS_PER_FRAME); ++i) {
            picture.referenceNameSlotIndices[i] = -1;
            if (frame_.intra()) continue;
            const int place = frame_.references[i], slot = kept_[place].slot;
            picture.referenceNameSlotIndices[i] = slot;
            if (std::none_of(coded.references.begin(), coded.references.end(), [&](const SlotPicture& p) { return p.slot == slot; }))
                coded.references.push_back(describe(slot, references_[place]));
        }
        const int into = freeSlot();
        if (into < 0) return false;
        coded.into = describe(into, left);

        frame_.link();
        StdVideoDecodeAV1PictureInfo info = frame_.picture;
        hints(frame_.picture.OrderHints, info.OrderHints);
        for (uint32_t& offset : tiles_.offsets) offset -= uint32_t(headerAt_);
        picture.pStdPictureInfo = &info;
        picture.frameHeaderOffset = 0;
        picture.tileCount = uint32_t(tiles_.offsets.size());
        picture.pTileOffsets = tiles_.offsets.data();
        picture.pTileSizes = tiles_.sizes.data();
        coded.next = &picture;

        Kept made;
        made.slot = into;
        if (!session_->decode(coded, made.picture)) return false;
        for (int i = 0; i < kPlaces; ++i) {
            if (!(refresh >> i & 1)) continue;
            references_[i] = left;
            kept_[i] = made;
        }
        if (frame_.picture.frame_type == STD_VIDEO_AV1_FRAME_TYPE_KEY) needsKey_ = false;
        if (frame_.show) showing.push_back({made.picture, pts});
        return true;
    }

    const Device device_;
    const PictureColour container_;
    const bool shiftedHints_;
    std::unique_ptr<Av1Sequence> sequence_;
    std::vector<uint8_t> sequenceBytes_;
    VkVideoDecodeAV1ProfileInfoKHR profile_{};   // the session's
    std::unique_ptr<Session> session_;
    Av1Reference references_[kPlaces];
    Kept kept_[kPlaces];
    bool needsKey_ = false;

    // The frame whose tiles are being gathered.
    Av1Frame frame_;
    Av1Tiles tiles_;
    size_t headerAt_ = 0;
    bool begun_ = false;
};

} // namespace

std::unique_ptr<Stream> createAv1Stream(const Device& device, std::span<const uint8_t> configuration, const PictureColour& container) {
    return std::make_unique<Av1Stream>(device, configuration, container);
}

#else

std::unique_ptr<Stream> createAv1Stream(const Device&, std::span<const uint8_t>, const PictureColour&) { return nullptr; }

#endif

} // namespace bro::video::hw
