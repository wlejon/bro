#pragma once

#include "webgl/essl/essl_ast.h"
#include "webgl/vulkan/webgl_vk_types.h"

#include <cstdint>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

namespace bro::webgl::vk::glsl {

/// WebGL's shading languages (GLSL ES 1.00 and 3.00) on Vulkan, by bro's own
/// compiler (webgl/essl). Compiling reads and checks one shader. Linking puts
/// two together: it settles what each attribute, varying, uniform, block and
/// sampler is by the uses both stages make of it, places every resource at a
/// binding of one descriptor set, and has the two stages' SPIR-V made for
/// that. What it settled is what the program reports.

using Limits = essl::Limits;

/// Read and check one shader; null, with why in `log`, if it does not compile.
/// A WebGL 1 context (`webgl1`) takes GLSL ES 1.00 only.
std::shared_ptr<const essl::Shader> compile(const std::string& source, GLenum type, const Limits& limits,
                                            std::string& log, bool webgl1 = false);

struct LinkResult {
    bool ok = false;
    std::string log;
    std::vector<uint32_t> vertSpirv;
    std::vector<uint32_t> fragSpirv;
    ProgramInterface iface;
};

/// Link a vertex and a fragment shader. `boundAttribs` are the program's
/// bindAttribLocation calls; a location given in the source takes precedence.
/// With feedback varyings, the vertex stage also stores them (see
/// kFeedbackBinding), and linking fails if one is not an output of it or the
/// set exceeds the WebGL 2 limits.
LinkResult link(const essl::Shader& vertex, const essl::Shader& fragment,
                const std::unordered_map<std::string, GLuint>& boundAttribs, const Limits& limits,
                const FeedbackRequest& feedback = {});

/// What a GLSL type enum is made of (TypeInfo is in webgl_vk_types.h).
TypeInfo typeInfo(GLenum type);

} // namespace bro::webgl::vk::glsl
