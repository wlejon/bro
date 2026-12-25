#include "render/deep_picture.h"

#include "broimage/decode.h"

#include <cstring>
#include <utility>

namespace bro::render {

namespace {

bool isDeepPng(const uint8_t* p, size_t size) {
    if (size < 33 || std::memcmp(p, "\x89PNG\r\n\x1a\n", 8) != 0) return false;
    if (p[24] == 16) return true;
    // What it says of its colours comes before its pixels.
    for (size_t at = 8; at + 12 <= size;) {
        const size_t length = size_t(p[at]) << 24 | size_t(p[at + 1]) << 16 | size_t(p[at + 2]) << 8 | p[at + 3];
        const uint8_t* const type = p + at + 4;
        if (!std::memcmp(type, "iCCP", 4) || !std::memcmp(type, "cICP", 4)) return true;
        if (!std::memcmp(type, "IDAT", 4) || length > size - at - 12) return false;
        at += length + 12;
    }
    return false;
}

bool isDeepJpeg(const uint8_t* p, size_t size) {
    if (size < 4 || p[0] != 0xff || p[1] != 0xd8) return false;
    for (size_t at = 2; at + 4 <= size && p[at] == 0xff;) {
        const uint8_t marker = p[at + 1];
        if (marker == 0xff) { ++at; continue; }   // filling
        if (marker == 0xda) return false;         // the pixels
        const size_t length = size_t(p[at + 2]) << 8 | p[at + 3];
        if (length < 2 || length > size - at - 2) return false;
        if (marker == 0xe2 && length >= 14 && !std::memcmp(p + at + 4, "ICC_PROFILE", 12)) return true;
        at += length + 2;
    }
    return false;
}

gfx::ImageRef decoded(const std::vector<uint8_t>& file) {
    broimage::ImageF32 in;   // linear light, straight alpha
    if (!broimage::decode_memory_f32(file.data(), file.size(), broimage::ColorSpace::DisplayP3, in, nullptr)) return nullptr;
    if (in.width <= 0 || in.height <= 0 || in.channels != 4) return nullptr;
    const size_t pixels = size_t(in.width) * size_t(in.height);
    if (in.pixels.size() < pixels * 4) return nullptr;
    auto own = std::make_shared_for_overwrite<uint16_t[]>(pixels * 4);
    uint16_t* const to = own.get();
    gfx::writeMultiplied(in.pixels.data(), gfx::Space::DisplayP3Linear, to, {gfx::Space::DisplayP3, true}, pixels);
    return gfx::Image::wide(to, in.width, in.height, gfx::Space::DisplayP3, std::move(own));
}

}  // namespace

std::shared_ptr<DeepPicture> DeepPicture::of(const uint8_t* file, size_t size) {
    if (!file || !(isDeepPng(file, size) || isDeepJpeg(file, size))) return nullptr;
    auto out = std::make_shared<DeepPicture>(gfx::ImageRef());
    out->file_.assign(file, file + size);
    return out;
}

gfx::ImageRef DeepPicture::picture() {
    std::call_once(once_, [this] {
        if (!file_.empty()) made_ = decoded(file_);
    });
    return made_;
}

}  // namespace bro::render
