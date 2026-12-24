#pragma once

// The arithmetic of constants, exact in the types it is done in: what a module
// computes as it is compiled, and a pipeline from its overrides.

#include "webgpu/wgsl/wgsl_ast.h"

namespace bro::webgpu::wgsl {

/// The nearest value a float type has: infinite if it is beyond them.
double quantize(TypeKind type, double v);
uint32_t halfBits(double v);
double fromHalfBits(uint32_t bits);

/// Why a value could not be computed; the functions below return false with it.
using Why = std::string;

/// A scalar made another type's. `implicit`: only if it is the same number.
bool convertScalar(Scalar v, TypeKind from, TypeKind to, bool implicit, Scalar& out, Why& why);

/// A constant given a type its own converts to without being asked.
bool convertValue(const Type* from, const Type* to, const Value& v, Value& out, Why& why);

/// The value of `e` from its args'. For any kind but Const, Var, Load,
/// AddressOf, Deref and Call.
using Operands = std::vector<const Value*>;
bool fold(const Expr& e, const Operands& args, Value& out, Why& why);

/// Whether a built-in function is of values alone.
inline bool isFoldable(Fn fn) { return fn <= Fn::Unpack2x16Float; }
bool foldBuiltin(const Expr& e, const Operands& args, Value& out, Why& why);

/// A scalar of the type, checked: an error for a float that is not finite.
bool push(Value& out, TypeKind type, double v, Why& why);

/// Integers wrap in a concrete type and may not overflow an abstract one.
bool addInt(TypeKind type, int64_t a, int64_t b, int64_t& out, Why& why);
bool subInt(TypeKind type, int64_t a, int64_t b, int64_t& out, Why& why);
bool mulInt(TypeKind type, int64_t a, int64_t b, int64_t& out, Why& why);

/// The zero value.
Value zeroValue(const Type* t);

} // namespace bro::webgpu::wgsl
