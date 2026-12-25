#pragma once

// GPUExternalTexture: a video's picture, as the planes and the matrices a
// texture_external is in SPIR-V (webgpu/spirv/spirv_generate.h).

#include "webgpu/gpu/device.h"
#include "webgpu/gpu/resources.h"

#include <memory>

namespace bro::webgpu {

class GPUExternalTexture final : public GPUObject {
public:
    GPUExternalTexture(std::shared_ptr<GPUDevice> device, const ExternalTextureDescriptor& descriptor);
    /// Over a view, for a texture view bound where a layout has an external texture.
    GPUExternalTexture(std::shared_ptr<GPUDevice> device, std::shared_ptr<GPUTextureView> view);

    /// The picture is gone: binding it is an error, and so is submitting what binds it.
    void expire();
    bool expired() const { return expired_; }

    // --- For the module's own classes ---
    /// One plane is there twice when the picture has but one.
    const std::shared_ptr<GPUTextureView>& plane(int index) const { return planes_[index]; }
    const std::shared_ptr<GPUBuffer>& params() const { return params_; }

private:
    std::shared_ptr<GPUTextureView> planes_[2];
    std::shared_ptr<GPUBuffer> params_;
    bool own_ = true;       // the planes are its own
    bool expired_ = false;
};

} // namespace bro::webgpu
