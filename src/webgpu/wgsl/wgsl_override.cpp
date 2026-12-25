// What a pipeline's constants make of a module's overrides.

#include "webgpu/wgsl/wgsl_fold.h"

#include <cmath>

namespace bro::webgpu::wgsl {

namespace {

using Constants = std::unordered_map<std::string, double>;

std::string keyOf(const Var& v) { return v.id >= 0 ? std::to_string(v.id) : v.name; }

bool given(const Var& v, double n, Value& out, std::string& error) {
    Scalar s;
    const TypeKind kind = v.type->kind;
    bool fits = std::isfinite(n);
    if (kind == TypeKind::Bool) {
        s.i = n != 0;
    } else if (v.type->isFloat()) {
        s.f = quantize(kind, n);
        fits = fits && std::isfinite(s.f);
    } else if (fits) {
        const double whole = std::trunc(n);
        fits = kind == TypeKind::I32 ? whole >= -2147483648.0 && whole <= 2147483647.0 : whole >= 0 && whole <= 4294967295.0;
        if (fits) s.i = static_cast<int64_t>(whole);
    }
    if (!fits) {
        error = "the constant '" + keyOf(v) + "' does not fit " + typeName(v.type);
        return false;
    }
    out = {s};
    return true;
}

// An override's value, those it is made of first.
bool settle(const Var& v, const Constants& constants, OverrideValues& out, std::string& error);

bool settleAll(const Expr& e, const Constants& constants, OverrideValues& out, std::string& error) {
    if (e.stage != Stage::Override) return true;
    if (e.kind == Expr::Kind::Var) return settle(*e.var, constants, out, error);
    for (const Expr* a : e.args)
        if (!settleAll(*a, constants, out, error)) return false;
    return true;
}

bool settle(const Var& v, const Constants& constants, OverrideValues& out, std::string& error) {
    if (out.count(&v)) return true;
    if (const auto it = constants.find(keyOf(v)); it != constants.end()) return given(v, it->second, out[&v], error);
    if (!v.init) {
        error = "the override '" + v.name + "' has no value: '" + keyOf(v) + "' is not among the constants";
        return false;
    }
    if (!settleAll(*v.init, constants, out, error)) return false;
    std::string why;
    std::optional<Value> value = evaluate(*v.init, out, why);
    if (!value) {
        error = "the override '" + v.name + "': " + why;
        return false;
    }
    out[&v] = std::move(*value);
    return true;
}

} // namespace

std::optional<Value> evaluate(const Expr& e, const OverrideValues& overrides, std::string& error) {
    if (e.isConst()) return e.value;
    if (e.kind == Expr::Kind::Var) {
        if (const auto it = overrides.find(e.var); it != overrides.end()) return it->second;
        error = "'" + e.var->name + "' has no value before the shader runs";
        return std::nullopt;
    }
    if (e.stage == Stage::Runtime || e.args.empty()) {
        error = "the expression has no value before the shader runs";
        return std::nullopt;
    }
    std::vector<Value> values;
    values.reserve(e.args.size());
    for (const Expr* a : e.args) {
        std::optional<Value> v = evaluate(*a, overrides, error);
        if (!v) return std::nullopt;
        values.push_back(std::move(*v));
        const bool decides = values.size() == 1 && ((e.op == Op::LogAnd && !values[0][0].i) || (e.op == Op::LogOr && values[0][0].i));
        if (e.kind == Expr::Kind::Binary && decides) return values[0];
    }
    Operands operands;
    for (const Value& v : values) operands.push_back(&v);
    Value out;
    if (!fold(e, operands, out, error)) return std::nullopt;
    return out;
}

uint32_t elementCount(const Type* array, const OverrideValues& overrides) {
    if (!array->countExpr) return array->count;
    std::string why;
    const std::optional<Value> n = evaluate(*array->countExpr, overrides, why);
    return n && (*n)[0].i > 0 ? static_cast<uint32_t>((*n)[0].i) : 0;
}

uint64_t sizeOf(const Type* type, const OverrideValues& overrides) {
    return type->isArray() && type->countExpr ? static_cast<uint64_t>(type->stride) * elementCount(type, overrides) : type->size;
}

std::array<uint32_t, 3> workgroupSize(const EntryPoint& entry, const OverrideValues& overrides) {
    std::array<uint32_t, 3> size = {0, 0, 0};
    std::string why;
    for (size_t i = 0; i < 3; ++i) {
        if (!entry.func->workgroupSize[i]) continue;
        const std::optional<Value> n = evaluate(*entry.func->workgroupSize[i], overrides, why);
        if (n && (*n)[0].i > 0) size[i] = static_cast<uint32_t>((*n)[0].i);
    }
    return size;
}

bool resolveOverrides(const Module& module, const EntryPoint& entry, const std::unordered_map<std::string, double>& constants,
                      OverrideValues& out, std::string& error) {
    out.clear();
    for (const auto& [key, n] : constants) {
        bool known = false;
        for (const Var* v : module.overrides) known = known || keyOf(*v) == key;
        if (!known) {
            error = "there is no override '" + key + "' in the module";
            return false;
        }
    }
    for (const Var* v : entry.overrides)
        if (!settle(*v, constants, out, error)) return false;
    if (entry.stage == ShaderStage::Compute)
        for (const uint32_t n : workgroupSize(entry, out))
            if (!n) {
                error = "the workgroup size of '" + entry.name + "' is not at least 1 each way";
                return false;
            }
    for (const Var* v : entry.workgroupVars)
        if (v->type->isArray() && !elementCount(v->type, out)) {
            error = "the array '" + v->name + "' does not have at least one element";
            return false;
        }
    return true;
}

} // namespace bro::webgpu::wgsl
