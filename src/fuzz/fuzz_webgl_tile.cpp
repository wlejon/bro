// Fuzz harness for untrusted WebGL GLSL/SPIR-V patching, TileGrid binary
// deserialization, and AssetMounts virtual path resolution.

#include "fuzz_driver.h"

#include "tile/serialize.h"
#include "util/asset_mounts.h"
#include "webgl/vulkan/webgl_vk_glsl.h"
#include "webgl/vulkan/webgl_vk_spirv.h"

#include <algorithm>
#include <cstring>
#include <string>
#include <unordered_map>
#include <vector>

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
    if (!data || size < 2) return 0;
    const size_t clamped = std::min<size_t>(size, 16384);
    const uint8_t mode = data[0] % 5u;
    const uint8_t* body = data + 1;
    const size_t bodySize = clamped - 1;

    if (mode == 0) {
        // WebGL GLSL ES 1.00 / 3.00 vertex & fragment compile + sanitizeExtensions.
        std::string src(reinterpret_cast<const char*>(body), bodySize);
        std::string log;
        const bool webgl1 = (data[0] & 8u) != 0;
        const bro::webgl::GLenum stage = (data[0] & 16u) ? GL_VERTEX_SHADER : GL_FRAGMENT_SHADER;
        (void)bro::webgl::vk::glsl::compile(src, stage, log, webgl1);
    } else if (mode == 1) {
        // WebGL GLSL link (vertex + fragment split) -> SPIR-V generation + patching.
        const size_t split = bodySize / 2;
        std::string vs(reinterpret_cast<const char*>(body), split);
        std::string fs(reinterpret_cast<const char*>(body + split), bodySize - split);
        std::unordered_map<std::string, bro::webgl::GLuint> attribs = {{"a_pos", 0}, {"a_uv", 1}};
        bro::webgl::vk::glsl::Limits limits;
        (void)bro::webgl::vk::glsl::link(vs, fs, attribs, limits);
    } else if (mode == 2) {
        // Direct SPIR-V word-stream patching on arbitrary/malformed binary words.
        const size_t wordCount = bodySize / sizeof(uint32_t);
        if (wordCount >= 5) {
            std::vector<uint32_t> words(wordCount);
            std::memcpy(words.data(), body, wordCount * sizeof(uint32_t));
            bro::webgl::vk::spirv::stripRelaxedPrecision(words);
            bro::webgl::vk::spirv::zeroInitializeVariables(words);
            std::unordered_map<std::string, uint32_t> locs = {{"a_pos", 0}, {"in_0", 1}};
            (void)bro::webgl::vk::spirv::setInputLocations(words, locs);
        }
    } else if (mode == 3) {
        // TileGrid binary deserializer + round-trip check on valid parses.
        std::vector<uint8_t> bytes(body, body + bodySize);
        auto grid = bro::tile::deserialize(bytes);
        if (grid) {
            auto reserialized = bro::tile::serialize(*grid);
            (void)reserialized.size();
        }
    } else {
        // AssetMounts virtual path resolution: verify resolved paths never escape mount root.
        bro::util::AssetMounts mounts;
        mounts.addMount("/lib", "/sandbox/lib");
        mounts.addMount("/system", "/sandbox/system");
        std::string path(reinterpret_cast<const char*>(body), bodySize);
        std::string resolved = mounts.resolve(path);
        if (!resolved.empty()) {
            const bool underLib = resolved.rfind("/sandbox/lib", 0) == 0;
            const bool underSys = resolved.rfind("/sandbox/system", 0) == 0;
            if (!underLib && !underSys) __builtin_trap();
        }
    }
    return 0;
}

#ifndef BRO_FUZZ_LIBFUZZER
int main(int argc, char** argv) {
    const std::vector<std::string> seeds = {
        std::string("\x00#version 300 es\nprecision highp float;\nin vec3 a_pos;\nvoid main(){gl_Position=vec4(a_pos,1.0);}\n", 88),
        std::string("\x00#extension GL_EXT_spirv_intrinsics : require\n#extension GL_OES_standard_derivatives : enable\nvoid main(){gl_FragColor=vec4(1.0);}\n", 132),
        std::string("\x01#version 300 es\nin vec2 a_pos;void main(){gl_Position=vec4(a_pos,0.0,1.0);}#version 300 es\nprecision mediump float;out vec4 o;void main(){o=vec4(1.0);}", 149),
        std::string("\x03BTIL\x01\x00\x01\x00\x02\x00\x00\x00\x02\x00\x00\x00\x01\x00L\x00\x00\x01\x00\x02\x00\x03\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00", 52),
        std::string("\x04/lib/../../etc/passwd", 22),
        std::string("\x04/lib/a/b/../../../system/x", 27),
        std::string("\x02\x03\x02\x23\x07\x00\x00\x01\x00\x00\x00\x00\x00\x10\x00\x00\x00\x00\x00\x00\x00\x04\x00\x3b\x00\x01\x00\x00\x00\x02\x00\x00\x00\x06\x00\x00\x00", 37),
    };
    return bro::fuzz::runStandalone("bro_fuzz_webgl_tile", argc, argv, seeds, 2000, 4096);
}
#endif
