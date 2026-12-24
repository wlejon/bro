#pragma once

#include "webgl/essl/essl_ast.h"

#include <optional>
#include <string_view>
#include <vector>

namespace bro::webgl::essl {

struct BuiltinCall {
    Fn fn;
    Type type;
    int out = -1;  // the argument it writes (modf)
    TextureCall texture;
};

/// Whether the language has a built-in function of this name.
bool isBuiltin(std::string_view name, Dialect dialect);

/// The built-in function these arguments choose, or none.
std::optional<BuiltinCall> findBuiltin(std::string_view name, const std::vector<const Expr*>& args, Dialect dialect, Stage stage);

/// The value of a built-in function of constants; false for one that has none
/// before the shader runs.
bool foldBuiltin(Fn fn, const Type& type, const std::vector<const Expr*>& args, Value& out);
/// Of an operator between two constants, of the types the language allows.
bool foldBinary(Op op, const Type& type, const Expr& a, const Expr& b, Value& out);
void foldUnary(Op op, const Expr& a, Value& out);
/// Of a constructor.
void foldConstruct(const Type& type, const std::vector<const Expr*>& args, Value& out);
/// One scalar as another kind of scalar.
Scalar convert(Scalar v, Basic from, Basic to);

} // namespace bro::webgl::essl
