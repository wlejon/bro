#pragma once
// Internal C++ bridge for compiling JS functions into native JIT CompiledJsAd
// handles (shared by native_ad.cpp and native_prob.cpp for zero-marshaling
// JIT Jacobians/Hessians in iLQR, DDP, NUTS, SVGD, and VI).

#include "codegen-brass/js_autodiff.h"
#include "embed/embed.h"

#include <memory>
#include <string>

namespace bro::bronze_host {

/// Extract JS function source via `fn.toString()` (or direct string) and compile
/// through `bronze::autodiff::compileJsAutodiff`. Returns nullptr on failure.
std::shared_ptr<bronze::autodiff::CompiledJsAd> tryCompileJsAdFunction(
    bronze::Value fnVal,
    const bronze::autodiff::JsAdOptions& opts,
    std::string& errOut);

}  // namespace bro::bronze_host
