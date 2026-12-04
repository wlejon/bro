#pragma once

#include "scene/vulkan/draw/scene_mesh_drawer.h"

namespace bro::scene::vk::mesh_drawer_detail {

inline constexpr const char* kVsEntries[kMeshKindCount] = {
    "mesh_vert", "mesh_instanced_vert", "mesh_skinned_vert",
    "mesh_scatter_vert", "mesh_tube_vert", "mesh_veg_vert", "mesh_instanced_veg_vert",
};
inline constexpr const char* kVsPassthroughEntries[3] = {
    "mesh_hook_passthrough_vert", "mesh_skinned_hook_passthrough_vert", "mesh_instanced_hook_passthrough_vert",
};
// By (shading: built-in, vegetation, bark) (lit, G-buffer) (whole, cuts).
inline constexpr const char* kFsEntries[3][2][2] = {
    {{"mesh_frag", "mesh_cuts_frag"}, {"mesh_gbuf_frag", "mesh_gbuf_cuts_frag"}},
    {{"mesh_veg_frag", "mesh_veg_cuts_frag"}, {"mesh_veg_gbuf_frag", "mesh_veg_gbuf_cuts_frag"}},
    {{"mesh_bark_frag", "mesh_bark_cuts_frag"}, {"mesh_bark_gbuf_frag", "mesh_bark_gbuf_cuts_frag"}},
};

inline SceneRenderer::CustomShaderTarget shaderTarget(MeshKind kind) {
    switch (kind) {
    case MeshKind::Instanced:
    case MeshKind::InstancedVegetation: return SceneRenderer::CustomShaderTarget::Instanced;
    case MeshKind::Skinned: return SceneRenderer::CustomShaderTarget::Skinned;
    case MeshKind::Static:
    case MeshKind::Vegetation:
    case MeshKind::Scatter:
    case MeshKind::Tube: break;
    }
    return SceneRenderer::CustomShaderTarget::Static;
}

namespace raster {
inline constexpr uint32_t kTranslucent = 1;
inline constexpr uint32_t kTwoSided = 2;
inline constexpr uint32_t kLines = 4;
inline constexpr uint32_t kMirrored = 8;
inline constexpr uint32_t kNoDepth = 16;
// It cuts pixels (a near clip or an alpha cutoff): the *_cuts_frag entry
// points (draw/mesh_main.bk), the only ones that discard. A fragment stage
// that can discard is depth-tested after it shades, so every layer behind
// the nearest is shaded too.
inline constexpr uint32_t kCuts = 32;
// Alpha to coverage (MeshDraw::coverage): the multisample state's.
inline constexpr uint32_t kCoverage = 64;
inline constexpr uint32_t kCount = 128;
}

}  // namespace bro::scene::vk::mesh_drawer_detail
