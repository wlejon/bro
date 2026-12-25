// queue.copyExternalImageToTexture: the image's 8-bit pixels in the texture's
// format, alpha and colour space, then as writeTexture.

#include "webgpu/gpu/copies.h"
#include "webgpu/gpu/device.h"
#include "webgpu/gpu/half.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace bro::webgpu {

namespace {

bool takesImages(TextureFormat format) {
    switch (format) {
    case TextureFormat::R8Unorm:
    case TextureFormat::R16Float:
    case TextureFormat::R32Float:
    case TextureFormat::RG8Unorm:
    case TextureFormat::RG16Float:
    case TextureFormat::RG32Float:
    case TextureFormat::RGBA8Unorm:
    case TextureFormat::RGBA8UnormSrgb:
    case TextureFormat::BGRA8Unorm:
    case TextureFormat::BGRA8UnormSrgb:
    case TextureFormat::RGB10A2Unorm:
    case TextureFormat::RGBA16Float:
    case TextureFormat::RGBA32Float: return true;
    default: return false;
    }
}

float toLinear(float v) { return v <= 0.04045f ? v / 12.92f : std::pow((v + 0.055f) / 1.055f, 2.4f); }
float toEncoded(float v) { return v <= 0.0031308f ? v * 12.92f : 1.055f * std::pow(v, 1.0f / 2.4f) - 0.055f; }

// sRGB's colours in Display P3, both with sRGB's curve.
void toDisplayP3(float c[4]) {
    const float r = toLinear(c[0]), g = toLinear(c[1]), b = toLinear(c[2]);
    c[0] = toEncoded(0.8224621f * r + 0.1775380f * g);
    c[1] = toEncoded(0.0331941f * r + 0.9668058f * g);
    c[2] = toEncoded(0.0170827f * r + 0.0723974f * g + 0.9105199f * b);
}

uint32_t unorm(float v, float most) { return static_cast<uint32_t>(std::clamp(v, 0.0f, 1.0f) * most + 0.5f); }

void store(TextureFormat format, const float c[4], uint8_t* out) {
    const uint32_t channels = formatInfo(format).channels;
    switch (format) {
    case TextureFormat::RGB10A2Unorm: {
        const uint32_t v = unorm(c[0], 1023.0f) | unorm(c[1], 1023.0f) << 10 | unorm(c[2], 1023.0f) << 20 |
                           unorm(c[3], 3.0f) << 30;
        std::memcpy(out, &v, 4);
        return;
    }
    case TextureFormat::R16Float:
    case TextureFormat::RG16Float:
    case TextureFormat::RGBA16Float:
        for (uint32_t i = 0; i < channels; ++i) {
            const uint16_t v = toHalf(c[i]);
            std::memcpy(out + i * 2, &v, 2);
        }
        return;
    case TextureFormat::R32Float:
    case TextureFormat::RG32Float:
    case TextureFormat::RGBA32Float: std::memcpy(out, c, channels * sizeof(float)); return;
    case TextureFormat::BGRA8Unorm:
    case TextureFormat::BGRA8UnormSrgb:
        for (uint32_t i = 0; i < 4; ++i) out[i] = static_cast<uint8_t>(unorm(c[i < 3 ? 2 - i : 3], 255.0f));
        return;
    default:
        for (uint32_t i = 0; i < channels; ++i) out[i] = static_cast<uint8_t>(unorm(c[i], 255.0f));
        return;
    }
}

} // namespace

void toDisplayP3(uint8_t* rgba, size_t pixels) {
    for (size_t i = 0; i < pixels; ++i, rgba += 4) {
        float c[4] = {rgba[0] / 255.0f, rgba[1] / 255.0f, rgba[2] / 255.0f, 1.0f};
        toDisplayP3(c);
        for (int k = 0; k < 3; ++k) rgba[k] = static_cast<uint8_t>(unorm(c[k], 255.0f));
    }
}

bool GPUQueue::copyExternalImageToTexture(const ExternalImageSource& s, const ExternalImageDestination& d,
                                          const Extent3D& size, std::string* thrown) {
    if (uint64_t{s.originX} + size.width > s.width || uint64_t{s.originY} + size.height > s.height ||
        size.depthOrArrayLayers > 1) {
        if (thrown) *thrown = "copyExternalImageToTexture: the box is not within the image";
        return false;
    }
    if (device_.lost()) return true;
    std::string why = checkTextureCopy(device_, d, size, TextureUsage::CopyDst);
    if (why.empty()) {
        const GPUTexture& t = *d.texture;
        if (t.destroyed()) why = t.describe() + " is destroyed";
        else if (!(t.usage() & TextureUsage::RenderAttachment)) why = t.describe() + " is not a RENDER_ATTACHMENT";
        else if (t.dimension() != TextureDimension::D2) why = t.describe() + " is not 2d";
        else if (t.sampleCount() != 1) why = t.describe() + " is multisampled";
        else if (!takesImages(t.format())) why = "an image is not copied to " + std::string(nameOf(t.format()));
    }
    if (!why.empty()) {
        device_.validationError("copyExternalImageToTexture: " + why);
        return true;
    }
    if (isEmpty(size)) return true;

    const TextureFormat format = d.texture->format();
    const uint32_t bytes = formatInfo(format).blockBytes;
    const bool plain = (format == TextureFormat::RGBA8Unorm || format == TextureFormat::RGBA8UnormSrgb) &&
                       s.premultiplied == d.premultipliedAlpha && d.colorSpace == PredefinedColorSpace::Srgb;
    std::vector<uint8_t> texels(size_t{size.width} * size.height * bytes);
    for (uint32_t y = 0; y < size.height; ++y) {
        const uint32_t row = s.originY + (s.flipY ? size.height - 1 - y : y);
        const uint8_t* in = s.rgba + size_t{row} * s.stride + size_t{s.originX} * 4;
        uint8_t* out = texels.data() + size_t{y} * size.width * bytes;
        if (plain) {
            std::memcpy(out, in, size_t{size.width} * 4);
            continue;
        }
        for (uint32_t x = 0; x < size.width; ++x, in += 4, out += bytes) {
            float c[4] = {in[0] / 255.0f, in[1] / 255.0f, in[2] / 255.0f, in[3] / 255.0f};
            const float a = c[3];
            if (s.premultiplied && a > 0.0f)
                for (int i = 0; i < 3; ++i) c[i] = std::min(1.0f, c[i] / a);
            if (d.colorSpace == PredefinedColorSpace::DisplayP3) toDisplayP3(c);
            if (d.premultipliedAlpha)
                for (int i = 0; i < 3; ++i) c[i] *= a;
            store(format, c, out);
        }
    }
    TexelCopyBufferLayout layout;
    layout.bytesPerRow = size.width * bytes;
    layout.rowsPerImage = size.height;
    writeTexture(d, texels.data(), texels.size(), layout, size);
    return true;
}

} // namespace bro::webgpu
