#pragma once

#include "webgl/vulkan/webgl_vk_glsl.h"

#include <glslang/Public/ShaderLang.h>

#include <string>
#include <unordered_map>
#include <vector>

namespace bro::webgl::vk::glsl::detail {

inline constexpr const char* kDefaultBlockName = "BroDefaultUniforms";
// glslang maps samplers from binding 0, uniform blocks from kBlockShift and
// the default block (a block of its own on Vulkan) to kDefaultBlockBinding
// plus that shift. Every binding the program ends up with is read back from
// the reflection; these only keep the three ranges apart: samplers below
// kMaxTextureUnits, the 36 blocks after them, the default block after those
// and below kFeedbackBinding.
inline constexpr int kBlockShift = static_cast<int>(kMaxTextureUnits);
inline constexpr int kDefaultBlockBinding = 40;
static_assert(kBlockShift + kDefaultBlockBinding < static_cast<int>(kFeedbackBinding));

inline constexpr const char* kKeywordPrefix = "bro_kw_";

enum class Dialect { Es100, Es300 };

// The vertex source's inputs in declaration order, with the location the
// source gives one itself (layout(location)) or -1, read from the parse tree
// before the linker assigns the rest. Inputs without a location are placed in
// declaration order, which is what code that never asks (attribute 0 is the
// first one declared) relies on.
struct DeclaredInput {
    std::string name;
    int location = -1;
};

// A name as the program states it (`sampler`, `light.sampler[2]`), from the
// one glslang reports, and back.
std::string userName(std::string name);
std::string internalName(const std::string& name, Dialect dialect = Dialect::Es300);

// Program reflection & transform feedback interface (webgl_vk_glsl_reflect.cpp).
std::vector<DeclaredInput> declaredInputs(glslang::TShader& vs);

bool placeAttributes(glslang::TProgram& program, const std::vector<DeclaredInput>& declared,
                     const std::unordered_map<std::string, GLuint>& bound, const Limits& limits,
                     ProgramInterface& iface, std::string& log);

void reflectUniforms(glslang::TProgram& program, ProgramInterface& iface);

bool feedbackInterface(glslang::TShader& vs, const FeedbackRequest& request, ProgramInterface& iface,
                       std::string& log);

std::string captureEpilogue(const ProgramInterface& iface);

void reflectOutputs(glslang::TProgram& program, ProgramInterface& iface);

} // namespace bro::webgl::vk::glsl::detail
