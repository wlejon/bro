#pragma once

// The built-in functions: what there are, and which overload a call means.

#include "webgpu/wgsl/wgsl_ast.h"

namespace bro::webgpu::wgsl {

/// How far a type is from one it converts to by itself: 0 for the same, -1 if
/// it does not. Only abstract types are converted.
int conversionRank(const Type* from, const Type* to);

/// The nearest type that both scalars convert to, or null.
const Type* commonScalar(const Type* a, const Type* b);

struct BuiltinMatch {
    Fn fn = Fn::All;
    const Type* result = nullptr;
    std::vector<const Type*> params;  // what each argument is converted to
    TextureOperands texture;
};

bool isBuiltinFunction(std::string_view name);

/// The overload the arguments pick, by their types; nothing if none takes them.
/// `runtime`: an argument is not constant, so none may stay abstract.
std::optional<BuiltinMatch> matchBuiltin(TypeTable& types, std::string_view name, const std::vector<const Expr*>& args, bool runtime);
std::optional<BuiltinMatch> matchTexture(TypeTable& types, Fn fn, const std::vector<const Expr*>& args);

/// Whether a call that drops the result is an error.
bool mustUse(Fn fn);
/// The stages a function can run in, as bits: 1 vertex, 2 fragment, 4 compute.
unsigned stagesOf(Fn fn);

} // namespace bro::webgpu::wgsl
