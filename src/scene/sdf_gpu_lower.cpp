#include "scene/sdf_gpu_lower.h"

#if defined(BROMESH_HAS_BRASS_JIT)
#include <cmath>

namespace bro::scene {

using brass::BasicBlock;
using brass::Function;
using brass::Module;
using brass::Type;
using brass::Value;
using brass::codegen::SdfKernelBuilder;

// Helper that guarantees the radicand of Sqrt is defined by an OpFAdd with a
// strictly positive epsilon, satisfying both algebraic positivity and the
// static SPIR-V prover (`audit_div_and_sqrt`).
Value* safeSqrt(SdfKernelBuilder& kb, Value* v) {
    Value* nonNeg = kb.max_f32(v, kb.const_f32(0.0f));
    return kb.sqrt_f32(kb.add(nonNeg, kb.const_f32(1e-20f)));
}

Value* safeLength2(SdfKernelBuilder& kb, Value* a, Value* b) {
    return safeSqrt(kb, kb.fma(a, a, kb.mul(b, b)));
}

Value* safeLength3(SdfKernelBuilder& kb, Value* a, Value* b, Value* c) {
    return safeSqrt(kb, kb.fma(a, a, kb.fma(b, b, kb.mul(c, c))));
}

Value* lowerNoise3dSpirv(SdfKernelBuilder& kb, Value* px, Value* py, Value* pz) {
    Value* flrX = kb.floor_f32(px);
    Value* flrY = kb.floor_f32(py);
    Value* flrZ = kb.floor_f32(pz);

    Value* i0 = kb.builder().build_fptosi_i32_f32(flrX);
    Value* j0 = kb.builder().build_fptosi_i32_f32(flrY);
    Value* k0 = kb.builder().build_fptosi_i32_f32(flrZ);

    Value* oneI = kb.const_i32(1);
    Value* i1 = kb.builder().build_add(i0, oneI);
    Value* j1 = kb.builder().build_add(j0, oneI);
    Value* k1 = kb.builder().build_add(k0, oneI);

    Value* fx = kb.sub(px, flrX);
    Value* fy = kb.sub(py, flrY);
    Value* fz = kb.sub(pz, flrZ);

    Value* c3 = kb.const_f32(3.0f);
    Value* c2 = kb.const_f32(2.0f);
    Value* u = kb.mul(kb.mul(fx, fx), kb.sub(c3, kb.mul(fx, c2)));
    Value* v = kb.mul(kb.mul(fy, fy), kb.sub(c3, kb.mul(fy, c2)));
    Value* w = kb.mul(kb.mul(fz, fz), kb.sub(c3, kb.mul(fz, c2)));

    auto hashCorner = [&](Value* ix, Value* iy, Value* iz) -> Value* {
        Value* h = kb.builder().build_xor(ix, kb.builder().build_mul(iy, kb.const_i32(374761393)));
        h = kb.builder().build_xor(h, kb.builder().build_mul(iz, kb.const_i32(668265263)));
        Value* shift13 = kb.builder().build_lshr(h, kb.const_i32(13));
        h = kb.builder().build_mul(kb.builder().build_xor(h, shift13), kb.const_i32(1274126177));
        Value* shift16 = kb.builder().build_lshr(h, kb.const_i32(16));
        h = kb.builder().build_xor(h, shift16);

        Value* masked = kb.builder().build_and(h, kb.const_i32(0x7FFF));
        Value* hf = kb.builder().build_sitofp_f32_i32(masked);
        return kb.sub(kb.mul(hf, kb.const_f32(2.0f / 32767.0f)), kb.const_f32(1.0f));
    };

    Value* h000 = hashCorner(i0, j0, k0);
    Value* h100 = hashCorner(i1, j0, k0);
    Value* h010 = hashCorner(i0, j1, k0);
    Value* h110 = hashCorner(i1, j1, k0);
    Value* h001 = hashCorner(i0, j0, k1);
    Value* h101 = hashCorner(i1, j0, k1);
    Value* h011 = hashCorner(i0, j1, k1);
    Value* h111 = hashCorner(i1, j1, k1);

    Value* x00 = kb.lerp_f32(h000, h100, u);
    Value* x10 = kb.lerp_f32(h010, h110, u);
    Value* x01 = kb.lerp_f32(h001, h101, u);
    Value* x11 = kb.lerp_f32(h011, h111, u);

    Value* y0 = kb.lerp_f32(x00, x10, v);
    Value* y1 = kb.lerp_f32(x01, x11, v);
    return kb.lerp_f32(y0, y1, w);
}

Value* lowerCustomExprSpirv(
    SdfKernelBuilder& kb,
    const bromesh::SdfCustomExpr& expr,
    Value* px,
    Value* py,
    Value* pz) {
    using bromesh::SdfExprOp;
    if (expr.instructions.empty() || expr.resultReg < 0) {
        return kb.const_f32(0.0f);
    }
    std::vector<Value*> regs(expr.instructions.size(), kb.const_f32(0.0f));
    for (size_t i = 0; i < expr.instructions.size(); ++i) {
        const auto& ins = expr.instructions[i];
        auto reg = [&](int r) -> Value* {
            return (r >= 0 && static_cast<size_t>(r) < i) ? regs[static_cast<size_t>(r)] : kb.const_f32(0.0f);
        };
        switch (ins.op) {
            case SdfExprOp::VarX: regs[i] = px; break;
            case SdfExprOp::VarY: regs[i] = py; break;
            case SdfExprOp::VarZ: regs[i] = pz; break;
            case SdfExprOp::Const: regs[i] = kb.const_f32(ins.imm); break;
            case SdfExprOp::Neg: regs[i] = kb.builder().build_neg(reg(ins.a)); break;
            case SdfExprOp::Add: regs[i] = kb.add(reg(ins.a), reg(ins.b)); break;
            case SdfExprOp::Sub: regs[i] = kb.sub(reg(ins.a), reg(ins.b)); break;
            case SdfExprOp::Mul: regs[i] = kb.mul(reg(ins.a), reg(ins.b)); break;
            case SdfExprOp::Div: {
                Value* bVal = reg(ins.b);
                Value* absB = kb.abs_f32(bVal);
                Value* zero = kb.const_f32(0.0f);
                Value* eps = kb.const_f32(1e-6f);
                Value* negEps = kb.const_f32(-1e-6f);
                Value* signedEps = kb.builder().build_select(kb.builder().build_slt(bVal, zero), negEps, eps);
                Value* safeDen = kb.builder().build_select(kb.builder().build_sgt(absB, eps), bVal, signedEps);
                regs[i] = kb.div(reg(ins.a), safeDen);
                break;
            }
            case SdfExprOp::Sin: {
                if (auto* mod = kb.builder().current_module(); mod && !mod->has_external_symbol("sinf")) {
                    mod->add_external_symbol("sinf");
                }
                regs[i] = kb.builder().build_call("sinf", brass::Type::f32(), {reg(ins.a)});
                break;
            }
            case SdfExprOp::Cos: {
                if (auto* mod = kb.builder().current_module(); mod && !mod->has_external_symbol("cosf")) {
                    mod->add_external_symbol("cosf");
                }
                regs[i] = kb.builder().build_call("cosf", brass::Type::f32(), {reg(ins.a)});
                break;
            }
            case SdfExprOp::Abs: regs[i] = kb.abs_f32(reg(ins.a)); break;
            case SdfExprOp::Sqrt: regs[i] = safeSqrt(kb, reg(ins.a)); break;
            case SdfExprOp::Floor: regs[i] = kb.floor_f32(reg(ins.a)); break;
            case SdfExprOp::Min: regs[i] = kb.min_f32(reg(ins.a), reg(ins.b)); break;
            case SdfExprOp::Max: regs[i] = kb.max_f32(reg(ins.a), reg(ins.b)); break;
            case SdfExprOp::Clamp: regs[i] = kb.clamp_f32(reg(ins.a), reg(ins.b), reg(ins.c)); break;
            case SdfExprOp::Fma: regs[i] = kb.fma(reg(ins.a), reg(ins.b), reg(ins.c)); break;
        }
    }
    return regs[static_cast<size_t>(expr.resultReg)];
}

Value* lowerSdfNodeSpirv(
    SdfKernelBuilder& kb,
    const bromesh::SdfGraph& graph,
    int idx,
    Value* x,
    Value* y,
    Value* z) {
    using bromesh::SdfNode;
    using bromesh::SdfOp;
    if (idx < 0 || idx >= static_cast<int>(graph.size())) {
        return kb.const_f32(1e6f);
    }
    const SdfNode& node = graph.node(idx);
    Value* zero = kb.const_f32(0.0f);

    switch (node.op) {
        case SdfOp::Sphere:
            return kb.sub(safeLength3(kb, x, y, z), kb.const_f32(node.f0));

        case SdfOp::Box: {
            Value* qx = kb.sub(kb.abs_f32(x), kb.const_f32(node.v0.x));
            Value* qy = kb.sub(kb.abs_f32(y), kb.const_f32(node.v0.y));
            Value* qz = kb.sub(kb.abs_f32(z), kb.const_f32(node.v0.z));
            Value* mx = kb.max_f32(qx, zero);
            Value* my = kb.max_f32(qy, zero);
            Value* mz = kb.max_f32(qz, zero);
            Value* outside = safeLength3(kb, mx, my, mz);
            Value* inside = kb.min_f32(kb.max_f32(qx, kb.max_f32(qy, qz)), zero);
            return kb.add(outside, inside);
        }

        case SdfOp::RoundedBox: {
            Value* r = kb.const_f32(node.f0);
            Value* qx = kb.add(kb.sub(kb.abs_f32(x), kb.const_f32(node.v0.x)), r);
            Value* qy = kb.add(kb.sub(kb.abs_f32(y), kb.const_f32(node.v0.y)), r);
            Value* qz = kb.add(kb.sub(kb.abs_f32(z), kb.const_f32(node.v0.z)), r);
            Value* mx = kb.max_f32(qx, zero);
            Value* my = kb.max_f32(qy, zero);
            Value* mz = kb.max_f32(qz, zero);
            Value* outside = safeLength3(kb, mx, my, mz);
            Value* inside = kb.min_f32(kb.max_f32(qx, kb.max_f32(qy, qz)), zero);
            return kb.sub(kb.add(outside, inside), r);
        }

        case SdfOp::Cylinder: {
            Value* dx = kb.sub(safeLength2(kb, x, z), kb.const_f32(node.f0));
            Value* dy = kb.sub(kb.abs_f32(y), kb.const_f32(node.f1));
            Value* outside = safeLength2(kb, kb.max_f32(dx, zero), kb.max_f32(dy, zero));
            Value* inside = kb.min_f32(kb.max_f32(dx, dy), zero);
            return kb.add(outside, inside);
        }

        case SdfOp::Capsule: {
            Value* pax = kb.sub(x, kb.const_f32(node.v0.x));
            Value* pay = kb.sub(y, kb.const_f32(node.v0.y));
            Value* paz = kb.sub(z, kb.const_f32(node.v0.z));
            const float bax = node.v1.x - node.v0.x;
            const float bay = node.v1.y - node.v0.y;
            const float baz = node.v1.z - node.v0.z;
            const float baLen2 = std::max(bax * bax + bay * bay + baz * baz, 1e-12f);
            Value* dotPaBa = kb.fma(pax, kb.const_f32(bax),
                             kb.fma(pay, kb.const_f32(bay),
                                    kb.mul(paz, kb.const_f32(baz))));
            Value* h = kb.clamp_f32(kb.mul(dotPaBa, kb.const_f32(1.0f / baLen2)), zero, kb.const_f32(1.0f));
            Value* rx = kb.sub(pax, kb.mul(kb.const_f32(bax), h));
            Value* ry = kb.sub(pay, kb.mul(kb.const_f32(bay), h));
            Value* rz = kb.sub(paz, kb.mul(kb.const_f32(baz), h));
            return kb.sub(safeLength3(kb, rx, ry, rz), kb.const_f32(node.f0));
        }

        case SdfOp::Torus: {
            Value* qx = kb.sub(safeLength2(kb, x, z), kb.const_f32(node.f0));
            return kb.sub(safeLength2(kb, qx, y), kb.const_f32(node.f1));
        }

        case SdfOp::Plane:
            return kb.add(
                kb.fma(x, kb.const_f32(node.v0.x),
                       kb.fma(y, kb.const_f32(node.v0.y),
                              kb.mul(z, kb.const_f32(node.v0.z)))),
                kb.const_f32(node.f0));

        case SdfOp::Union: {
            Value* d1 = lowerSdfNodeSpirv(kb, graph, node.left, x, y, z);
            Value* d2 = lowerSdfNodeSpirv(kb, graph, node.right, x, y, z);
            return kb.op_union(d1, d2);
        }

        case SdfOp::Intersection: {
            Value* d1 = lowerSdfNodeSpirv(kb, graph, node.left, x, y, z);
            Value* d2 = lowerSdfNodeSpirv(kb, graph, node.right, x, y, z);
            return kb.op_intersection(d1, d2);
        }

        case SdfOp::Subtraction: {
            Value* d1 = lowerSdfNodeSpirv(kb, graph, node.left, x, y, z);
            Value* d2 = lowerSdfNodeSpirv(kb, graph, node.right, x, y, z);
            return kb.op_subtraction(d1, d2);
        }

        case SdfOp::SmoothUnion: {
            Value* d1 = lowerSdfNodeSpirv(kb, graph, node.left, x, y, z);
            Value* d2 = lowerSdfNodeSpirv(kb, graph, node.right, x, y, z);
            const float safeK = std::max(node.f0, 1e-6f);
            return kb.op_smooth_union(d1, d2, kb.const_f32(safeK));
        }

        case SdfOp::SmoothIntersection: {
            Value* d1 = lowerSdfNodeSpirv(kb, graph, node.left, x, y, z);
            Value* d2 = lowerSdfNodeSpirv(kb, graph, node.right, x, y, z);
            const float safeK = std::max(node.f0, 1e-6f);
            return kb.op_smooth_intersection(d1, d2, kb.const_f32(safeK));
        }

        case SdfOp::SmoothSubtraction: {
            Value* d1 = lowerSdfNodeSpirv(kb, graph, node.left, x, y, z);
            Value* d2 = lowerSdfNodeSpirv(kb, graph, node.right, x, y, z);
            const float safeK = std::max(node.f0, 1e-6f);
            return kb.op_smooth_subtraction(d1, d2, kb.const_f32(safeK));
        }

        case SdfOp::Translate: {
            Value* tx = kb.sub(x, kb.const_f32(node.v0.x));
            Value* ty = kb.sub(y, kb.const_f32(node.v0.y));
            Value* tz = kb.sub(z, kb.const_f32(node.v0.z));
            return lowerSdfNodeSpirv(kb, graph, node.left, tx, ty, tz);
        }

        case SdfOp::RotateY: {
            const float c = std::cos(node.f0);
            const float s = std::sin(node.f0);
            Value* vc = kb.const_f32(c);
            Value* vs = kb.const_f32(s);
            Value* rx = kb.sub(kb.mul(x, vc), kb.mul(z, vs));
            Value* rz = kb.add(kb.mul(x, vs), kb.mul(z, vc));
            return lowerSdfNodeSpirv(kb, graph, node.left, rx, y, rz);
        }

        case SdfOp::ScaleUniform: {
            const float s = (std::abs(node.f0) < 1e-6f) ? 1e-6f : node.f0;
            const float invS = 1.0f / s;
            Value* sx = kb.mul(x, kb.const_f32(invS));
            Value* sy = kb.mul(y, kb.const_f32(invS));
            Value* sz = kb.mul(z, kb.const_f32(invS));
            Value* d = lowerSdfNodeSpirv(kb, graph, node.left, sx, sy, sz);
            return kb.mul(d, kb.const_f32(s));
        }

        case SdfOp::Noise3D: {
            Value* nx = kb.mul(x, kb.const_f32(node.v0.x));
            Value* ny = kb.mul(y, kb.const_f32(node.v0.y));
            Value* nz = kb.mul(z, kb.const_f32(node.v0.z));
            Value* n = lowerNoise3dSpirv(kb, nx, ny, nz);
            return kb.mul(n, kb.const_f32(node.f0));
        }

        case SdfOp::Displace: {
            Value* d = lowerSdfNodeSpirv(kb, graph, node.left, x, y, z);
            Value* disp = lowerSdfNodeSpirv(kb, graph, node.right, x, y, z);
            return kb.add(d, disp);
        }

        case SdfOp::CustomExpr:
            return lowerCustomExprSpirv(kb, graph.customExprData(node.left), x, y, z);
    }
    return zero;
}


} // namespace bro::scene
#endif // BROMESH_HAS_BRASS_JIT
