#include "webgpu/gpu/external_texture.h"

#include "webgpu/gpu/copies.h"
#include "webgpu/spirv/spirv_generate.h"

#include <cstring>

namespace bro::webgpu {

namespace {

// (y, u, v, 1), as the planes' eight bits read, to red, green and blue.
void yuvRows(const util::YuvColour& colour, float out[3][4]) {
    double kr = 0.299, kb = 0.114;
    if (colour.matrix == util::YuvColour::Matrix::Bt709) kr = 0.2126, kb = 0.0722;
    if (colour.matrix == util::YuvColour::Matrix::Bt2020) kr = 0.2627, kb = 0.0593;
    const double kg = 1.0 - kr - kb;
    const double y = colour.full ? 1.0 : 255.0 / 219.0, c = colour.full ? 1.0 : 255.0 / 224.0;
    const double black = colour.full ? 0.0 : 16.0 / 255.0, middle = 128.0 / 255.0;
    const double u[3] = {0.0, -2.0 * (1.0 - kb) * kb / kg * c, 2.0 * (1.0 - kb) * c};
    const double v[3] = {2.0 * (1.0 - kr) * c, -2.0 * (1.0 - kr) * kr / kg * c, 0.0};
    for (int i = 0; i < 3; ++i) {
        out[i][0] = static_cast<float>(y);
        out[i][1] = static_cast<float>(u[i]);
        out[i][2] = static_cast<float>(v[i]);
        out[i][3] = static_cast<float>(-y * black - (u[i] + v[i]) * middle);
    }
}

// Where the shown picture's (u, v, 1) is in one that is shown turned clockwise.
void turnedRows(int rotation, float out[2][4]) {
    static constexpr float kRows[4][2][4] = {
        {{1, 0, 0, 0}, {0, 1, 0, 0}},
        {{0, 1, 0, 0}, {-1, 0, 1, 0}},
        {{-1, 0, 1, 0}, {0, -1, 1, 0}},
        {{0, -1, 1, 0}, {1, 0, 0, 0}},
    };
    std::memcpy(out, kRows[(rotation / 90) & 3], sizeof(kRows[0]));
}

std::shared_ptr<GPUTextureView> uploadPlane(GPUDevice& device, TextureFormat format, uint32_t width, uint32_t height,
                                            const void* texels, size_t size, uint32_t rowBytes) {
    TextureDescriptor d;
    d.label = "an external texture's plane";
    d.size = {width, height, 1};
    d.format = format;
    d.usage = TextureUsage::TextureBinding | TextureUsage::CopyDst;
    auto texture = device.createTexture(d);
    if (!texture->valid()) return nullptr;
    TexelCopyTextureInfo to;
    to.texture = texture;
    TexelCopyBufferLayout layout;
    layout.bytesPerRow = rowBytes;
    layout.rowsPerImage = height;
    device.queue()->writeTexture(to, texels, size, layout, d.size);
    return texture->createView();
}

std::shared_ptr<GPUBuffer> uploadParams(GPUDevice& device, const spirv::ExternalTextureParams& params) {
    BufferDescriptor d;
    d.label = "an external texture's parameters";
    d.size = sizeof(params);
    d.usage = BufferUsage::Uniform | BufferUsage::CopyDst;
    auto buffer = device.createBuffer(d);
    if (!buffer || !buffer->valid()) return nullptr;
    device.queue()->writeBuffer(buffer, 0, &params, sizeof(params));
    return buffer;
}

} // namespace

GPUExternalTexture::GPUExternalTexture(std::shared_ptr<GPUDevice> dev, const ExternalTextureDescriptor& d)
    : GPUObject(std::move(dev), "ExternalTexture", d.label) {
    if (device().lost()) return;
    const ExternalTextureSource& s = d.source;
    if (s.width == 0 || s.height == 0 || (!s.rgba && !(s.y && (s.uv || (s.u && s.v))))) {
        device().validationError("importExternalTexture: " + describe() + ": the picture is empty");
        return;
    }
    spirv::ExternalTextureParams params;
    const bool onSide = (s.rotation / 90) & 1;
    params.size[0] = onSide ? s.height : s.width;
    params.size[1] = onSide ? s.width : s.height;
    turnedRows(s.rotation, params.coords);
    if (s.rgba) {
        planes_[0] = uploadPlane(device(), TextureFormat::RGBA8Unorm, s.width, s.height, s.rgba,
                                 size_t{s.width} * s.height * 4, s.width * 4);
        planes_[1] = planes_[0];
    } else {
        params.planes = 2;
        yuvRows(s.colour, params.toRgb);
        planes_[0] = uploadPlane(device(), TextureFormat::R8Unorm, s.width, s.height, s.y,
                                 size_t{s.width} * s.height, s.width);
        const uint32_t cw = (s.width + 1) / 2, ch = (s.height + 1) / 2;
        const size_t samples = size_t{cw} * ch;
        std::vector<uint8_t> pairs;
        if (!s.uv) {
            pairs.resize(samples * 2);
            for (size_t i = 0; i < samples; ++i) {
                pairs[i * 2] = s.u[i];
                pairs[i * 2 + 1] = s.v[i];
            }
        }
        planes_[1] = uploadPlane(device(), TextureFormat::RG8Unorm, cw, ch, s.uv ? s.uv : pairs.data(), samples * 2,
                                 cw * 2);
    }
    params_ = uploadParams(device(), params);
    setValid(planes_[0] && planes_[1] && params_);
}

GPUExternalTexture::GPUExternalTexture(std::shared_ptr<GPUDevice> dev, std::shared_ptr<GPUTextureView> view)
    : GPUObject(std::move(dev), "ExternalTexture", view->label()), own_(false) {
    if (device().lost()) return;
    const Extent3D size = view->texture().mipSize(view->range().baseMip);
    planes_[0] = planes_[1] = std::move(view);
    spirv::ExternalTextureParams params;
    params.size[0] = size.width;
    params.size[1] = size.height;
    params_ = uploadParams(device(), params);
    setValid(params_ != nullptr);
}

void GPUExternalTexture::expire() {
    if (expired_) return;
    expired_ = true;
    if (!own_) return;
    for (const auto& plane : planes_)
        if (plane) plane->texturePtr()->destroy();
    if (params_) params_->destroy();
}

} // namespace bro::webgpu
