#pragma once

#include <cstdint>
#include <string>
#include <unordered_map>
#include <vector>

namespace bro::webgl::vk::spirv {

/// Edits glslang's SPIR-V for a WebGL program after code generation, where
/// what GL wants is not something the GLSL source can say.

/// Drop every RelaxedPrecision decoration. GLSL ES precision qualifiers are
/// hints desktop GL ignored, and bro's WebGL ran on desktop GL: a mediump
/// float stays 32-bit rather than becoming whatever a Vulkan driver (Apple's,
/// through MoltenVK, in particular) makes of relaxed precision.
void stripRelaxedPrecision(std::vector<uint32_t>& words);

/// Give every Private (global) and Function (local) variable without an
/// initializer a null one: WebGL defines an uninitialised variable as zero
/// (ANGLE initialises them), where SPIR-V leaves it undefined. PlayCanvas
/// accumulates its lighting into uninitialised globals (`vec3
/// dDiffuseLight; ... dDiffuseLight += ambient`), which came out black.
/// Variables of opaque types (samplers, images) are left as they are.
void zeroInitializeVariables(std::vector<uint32_t>& words);

/// Set the Location decoration of the Input variables named in `locations`
/// (attributes placed by bindAttribLocation or the linker rather than by the
/// source), and strip or demote any declared-but-inactive vertex Input
/// variables not in `locations` so they never collide with active locations
/// (VUID-StandaloneSpirv-OpEntryPoint-08721) or leave unbound shader inputs
/// (VUID-VkGraphicsPipelineCreateInfo-Input-07904). Returns false if a named
/// active input is not found.
bool setInputLocations(std::vector<uint32_t>& words,
                       const std::unordered_map<std::string, uint32_t>& locations);

/// Strip unused fragment Input variables and demote any remaining fragment
/// Input whose Location is not produced by `vertWords`'s Output interface to
/// a zero-initialized Private variable (GLSL ES allows unmatched/unused
/// varyings, whereas Vulkan forbids them under
/// VUID-RuntimeSpirv-OpEntryPoint-08743).
void sanitizeFragmentInputs(const std::vector<uint32_t>& vertWords,
                            std::vector<uint32_t>& fragWords);

} // namespace bro::webgl::vk::spirv
