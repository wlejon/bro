#pragma once

#include "webgpu/wgsl/wgsl_ast.h"

namespace bro::webgpu::wgsl {

/// WGSL's uniformity analysis: whether everything that all invocations have to
/// come to together is where they do. Derivatives, and the texture functions
/// that take them, are told of by the rule derivative_uniformity and subgroup
/// functions by subgroup_uniformity, as severe as the diagnostic filters at the
/// place say, and errors where none does. A barrier or a workgroupUniformLoad is
/// always an error. False if there was one.
bool checkUniformity(const Module& module, std::vector<Message>& messages);

} // namespace bro::webgpu::wgsl
