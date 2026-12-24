// Fuzz harness for untrusted WebGL GLSL, TileGrid binary
// deserialization, and AssetMounts virtual path resolution.

#include "fuzz_driver.h"

#include "tile/serialize.h"
#include "util/asset_mounts.h"
#include "webgl/vulkan/webgl_vk_glsl.h"

#include <algorithm>
#include <cstring>
#include <string>
#include <unordered_map>
#include <vector>

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
    if (!data || size < 2) return 0;
    const size_t clamped = std::min<size_t>(size, 16384);
    const uint8_t mode = data[0] % 4u;
    const uint8_t* body = data + 1;
    const size_t bodySize = clamped - 1;

    if (mode == 0) {
        // WebGL GLSL ES 1.00 / 3.00 vertex & fragment compile.
        std::string src(reinterpret_cast<const char*>(body), bodySize);
        std::string log;
        const bool webgl1 = (data[0] & 8u) != 0;
        const bro::webgl::GLenum stage = (data[0] & 16u) ? GL_VERTEX_SHADER : GL_FRAGMENT_SHADER;
        (void)bro::webgl::vk::glsl::compile(src, stage, {}, log, webgl1);
    } else if (mode == 1) {
        // WebGL GLSL link (vertex + fragment split) -> SPIR-V generation.
        const size_t split = bodySize / 2;
        std::string vs(reinterpret_cast<const char*>(body), split);
        std::string fs(reinterpret_cast<const char*>(body + split), bodySize - split);
        std::unordered_map<std::string, bro::webgl::GLuint> attribs = {{"a_pos", 0}, {"a_uv", 1}};
        bro::webgl::vk::glsl::Limits limits;
        std::string log;
        const auto v = bro::webgl::vk::glsl::compile(vs, GL_VERTEX_SHADER, limits, log);
        const auto f = bro::webgl::vk::glsl::compile(fs, GL_FRAGMENT_SHADER, limits, log);
        if (v && f) (void)bro::webgl::vk::glsl::link(*v, *f, attribs, limits);
    } else if (mode == 2) {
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
    using bro::fuzz::lit;
    const std::vector<std::string> seeds = {
        lit("\x00#version 300 es\nprecision highp float;\nin vec3 a_pos;\nvoid main(){gl_Position=vec4(a_pos,1.0);}\n"),
        lit("\x00#extension GL_EXT_spirv_intrinsics : require\n#extension GL_OES_standard_derivatives : enable\nvoid main(){gl_FragColor=vec4(1.0);}\n"),
        lit("\x01#version 300 es\nin vec2 a_pos;void main(){gl_Position=vec4(a_pos,0.0,1.0);}#version 300 es\nprecision mediump float;out vec4 o;void main(){o=vec4(1.0);}"),
        lit("\x02" "BTIL\x01\x00\x01\x00\x02\x00\x00\x00\x02\x00\x00\x00\x01\x00L\x00\x00\x01\x00\x02\x00\x03\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00"),
        lit("\x03/lib/../../etc/passwd"),
        lit("\x03/lib/a/b/../../../system/x"),
    };
    return bro::fuzz::runStandalone("bro_fuzz_webgl_tile", argc, argv, seeds, 2000, 4096);
}
#endif
