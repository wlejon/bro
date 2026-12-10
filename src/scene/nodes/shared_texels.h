#pragma once

// The bytes of a shader texture slot given as bytes (setShaderTexture with a
// Uint8Array), kept once however many slots are given the same: a scan's map
// on forty nodes is one block here and one image on the GPU
// (SceneGpuResources::sharedTexture). What is held does not change; a slot
// given other bytes holds other texels.

#include <cstddef>
#include <cstdint>
#include <memory>
#include <vector>

namespace bro::scene {

struct TexelShape {
    int w = 0, h = 0;
    int layers = 0;     // > 0: an array, or with `volume` a 3D texture's depth
    int channels = 4;   // 1, 2 or 4
    bool mipmap = false, repeat = false, volume = false;
    bool operator==(const TexelShape&) const = default;

    size_t bytes() const {
        return static_cast<size_t>(w) * static_cast<size_t>(h) * static_cast<size_t>(layers > 0 ? layers : 1) *
               static_cast<size_t>(channels);
    }
};

struct SharedTexels {
    TexelShape shape;
    std::vector<uint8_t> bytes;   // shape.bytes() of them
};

/// `data`'s first shape.bytes() as a slot holds them: those another slot
/// holds already, when they are the same in the same shape, else a copy.
std::shared_ptr<const SharedTexels> shareTexels(const TexelShape& shape, const uint8_t* data);

}  // namespace bro::scene
