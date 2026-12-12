#pragma once
// Backend-neutral output buffer descriptors for SceneGraph::exportGBufferToBuffers.

namespace bro::render {
class ComputeBuffer;
}  // namespace bro::render

namespace bro::scene {

/// Optional GPU destination ComputeBuffers (each >= width * height * 16 bytes,
/// laid out as flat row-major (W * H, 4) FP32). Any null pointer is skipped.
struct GBufferExportOutputs {
    render::ComputeBuffer* hdr = nullptr;      // linear HDR RGBA
    render::ComputeBuffer* ldr = nullptr;      // tonemapped LDR RGBA in [0, 1]
    render::ComputeBuffer* position = nullptr; // [worldX, worldY, worldZ, valid01]
    render::ComputeBuffer* normal = nullptr;   // [worldNx, worldNy, worldNz, valid01]
    render::ComputeBuffer* albedo = nullptr;   // [linearR, linearG, linearB, ao]
    render::ComputeBuffer* material = nullptr; // [roughness, metallic, sunVis, reversedZDepth]
};

}  // namespace bro::scene
