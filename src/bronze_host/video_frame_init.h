#pragma once

// What a VideoFrame is told in dictionaries (video_frame_init.cpp): formats by
// name, rects, plane layouts, colour spaces, metadata and transfer lists.

#include "bronze_host/host_builder.h"
#include "video/picture.h"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace bro::bronze_host {

/// A VideoColorSpaceInit as it was given; empty where nothing was said.
struct FrameSpace {
    std::string primaries, transfer, matrix;
    std::optional<bool> full;
};

/// VideoFrameMetadata.
struct FrameMetadata {
    std::optional<double> captureTime, receiveTime, rtpTimestamp;
};

struct FrameRect {
    int x = 0, y = 0, width = 0, height = 0;
};

struct PlaneLayout {
    size_t offset = 0, stride = 0;
};

struct FrameFormat {
    video::PictureFormat format = video::PictureFormat::RGBA;
    uint8_t depth = 8;
};

/// "I420P10" and the rest of VideoPixelFormat; nullopt for any other name.
std::optional<FrameFormat> frameFormatNamed(const std::string& name);
std::string frameFormatName(video::PictureFormat format, int depth);

/// A dictionary's member; undefined where `from` is no object.
Value frameMember(Value from, const char* key);
/// nullopt where it is missing; a TypeError where it is no number.
std::optional<double> frameNumber(Value from, const char* key);
std::string frameText(Value from, const char* key);
inline bool frameGiven(Value v) { return !ev::isUndefined(v) && !ev::isNull(v); }

/// `v` as a DOMRectInit inside `picture`, beginning at whole samples of every
/// plane; a TypeError otherwise.
FrameRect frameRectWithin(Value v, const video::Picture& picture, const char* what);

/// The page's PlaneLayouts for `planes`, or, without any, one after another.
/// `total` is the bytes they reach to. Planes that overlap are a TypeError.
std::vector<PlaneLayout> frameLayout(Value v, const video::PicturePlane* planes, int count, size_t& total);

FrameSpace frameSpaceOf(Value init);
util::YuvColour frameColourOf(const FrameSpace& space);
/// What a picture's own colours are called.
FrameSpace frameSpaceOfPicture(const video::Picture& picture);
/// A VideoColorSpace; of null members without a `space`.
Value frameSpaceValue(const FrameSpace* space);

FrameMetadata frameMetadataOf(Value init);
Value frameMetadataValue(const FrameMetadata& metadata);

/// The bytes of an ArrayBuffer or any view of one, a DataView too, which hold
/// until the next allocation. False for anything else.
bool frameBuffer(Value v, uint8_t*& data, size_t& size);

/// Checks an init's `transfer` list: ArrayBuffers, none twice or detached.
std::vector<ev::Persistent> frameTransferList(Value init);
void detachFrameBuffers(const std::vector<ev::Persistent>& buffers);

}  // namespace bro::bronze_host
