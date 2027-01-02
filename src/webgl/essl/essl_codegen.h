#pragma once

#include "webgl/essl/essl_ast.h"

#include <string>
#include <unordered_map>
#include <vector>

namespace bro::webgl::essl {

/// A varying the vertex stage also stores for transform feedback: a part of an
/// output, `components` words from `offset` of each vertex's record.
struct Capture {
    const Var* var = nullptr;
    Path path;
    Type type;
    uint32_t buffer = 0;
    uint32_t offset = 0;
};

/// Where a linked program's interface lies: what the two stages agree on, and
/// what the generated code decorates its variables with.
struct Plan {
    struct Uniform {
        std::string name;
        Type type;
        uint32_t offset = 0;
    };
    std::unordered_map<std::string, uint32_t> inputs;   // location, by name; one that is not here reads as zero
    std::unordered_map<std::string, uint32_t> outputs;  // one that is not here is kept to the stage
    std::vector<Uniform> uniforms;                      // the default block, std140
    std::unordered_map<std::string, uint32_t> blocks;   // binding of each uniform block
    std::unordered_map<std::string, uint32_t> samplers; // and of each sampler, by its path ("lights[0].map")
    uint32_t defaultBinding = 0;

    std::vector<Capture> captures;
    std::vector<uint32_t> captureStrides;  // words, by buffer
    uint32_t captureBinding = 0;
    uint32_t capturePushOffset = 0;
};

/// std140: what a type takes in a uniform block.
struct Layout {
    uint32_t align = 16;
    uint32_t size = 0;
    uint32_t stride = 0;  // of an array's elements
    bool overflow = false;
};
Layout std140(const Type& t, bool rowMajor);

/// Whether nothing of the type is data: a sampler, or a structure of them.
bool isOpaque(const Type& t);

/// The stage as SPIR-V 1.5. Throws CompileError for what is right by the
/// language and cannot be done.
///
/// Around the shader's main it does what GL has and Vulkan does not: outputs
/// and points start with a value, clip space's depth goes from [-w, w] to
/// [0, w], and window space has its y up, by the push constants
/// { float yOffset, yScale } (gl_FragCoord, gl_PointCoord, dFdy). Every variable
/// starts at zero, and an index out of range reads or writes the last element.
std::vector<uint32_t> generate(const Shader& shader, const Uses& uses, const Plan& plan);

} // namespace bro::webgl::essl
