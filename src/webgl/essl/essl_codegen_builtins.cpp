// SPIR-V of the built-in functions.

#include "webgl/essl/essl_generator.h"

#include <spirv/unified1/GLSL.std.450.h>

namespace bro::webgl::essl {

Id Generator::builtin(const Expr& e) {
    if (e.fn == Fn::Texture || e.fn == Fn::TexelFetch || e.fn == Fn::TextureSize) return texture(e);
    if (e.fn == Fn::Modf) return modf(e);
    const Type& t = e.type;
    const Type& in = e.args[0]->type;
    const Id out = type(t);
    std::vector<Id> a;
    for (const Expr* x : e.args) a.push_back(expr(*x));
    // A scalar among vectors is with each component.
    const auto wide = [&](size_t k, int rows) { if (e.args[k]->type.rows < rows) a[k] = splat(a[k], vec(e.args[k]->type.basic, rows)); };
    const int kind = in.basic == Basic::Float ? 0 : in.basic == Basic::Int ? 1 : in.basic == Basic::Uint ? 2 : 3;
    const auto x1 = [&](uint32_t f) { return ext(f, out, {a[0]}); };
    const auto x2 = [&](uint32_t f) { wide(0, t.rows); wide(1, t.rows); return ext(f, out, {a[0], a[1]}); };
    const auto test = [&](spv::Op f, spv::Op s, spv::Op u, spv::Op b = spv::OpNop) { return emit(kind == 0 ? f : kind == 1 ? s : kind == 2 ? u : b, out, {a[0], a[1]}); };
    switch (e.fn) {
        case Fn::Radians: return x1(GLSLstd450Radians);
        case Fn::Degrees: return x1(GLSLstd450Degrees);
        case Fn::Sin: return x1(GLSLstd450Sin);
        case Fn::Cos: return x1(GLSLstd450Cos);
        case Fn::Tan: return x1(GLSLstd450Tan);
        case Fn::Asin: return x1(GLSLstd450Asin);
        case Fn::Acos: return x1(GLSLstd450Acos);
        case Fn::Atan: return x1(GLSLstd450Atan);
        case Fn::Atan2: return x2(GLSLstd450Atan2);
        case Fn::Sinh: return x1(GLSLstd450Sinh);
        case Fn::Cosh: return x1(GLSLstd450Cosh);
        case Fn::Tanh: return x1(GLSLstd450Tanh);
        case Fn::Asinh: return x1(GLSLstd450Asinh);
        case Fn::Acosh: return x1(GLSLstd450Acosh);
        case Fn::Atanh: return x1(GLSLstd450Atanh);
        case Fn::Pow: return x2(GLSLstd450Pow);
        case Fn::Exp: return x1(GLSLstd450Exp);
        case Fn::Log: return x1(GLSLstd450Log);
        case Fn::Exp2: return x1(GLSLstd450Exp2);
        case Fn::Log2: return x1(GLSLstd450Log2);
        case Fn::Sqrt: return x1(GLSLstd450Sqrt);
        case Fn::InverseSqrt: return x1(GLSLstd450InverseSqrt);
        case Fn::Abs: return x1(kind == 0 ? GLSLstd450FAbs : GLSLstd450SAbs);
        case Fn::Sign: return x1(kind == 0 ? GLSLstd450FSign : GLSLstd450SSign);
        case Fn::Floor: return x1(GLSLstd450Floor);
        case Fn::Ceil: return x1(GLSLstd450Ceil);
        case Fn::Fract: return x1(GLSLstd450Fract);
        case Fn::Trunc: return x1(GLSLstd450Trunc);
        case Fn::Round: return x1(GLSLstd450Round);
        case Fn::RoundEven: return x1(GLSLstd450RoundEven);
        case Fn::Mod: wide(1, t.rows); return emit(spv::OpFMod, out, {a[0], a[1]});
        case Fn::Min: return x2(kind == 0 ? GLSLstd450FMin : kind == 1 ? GLSLstd450SMin : GLSLstd450UMin);
        case Fn::Max: return x2(kind == 0 ? GLSLstd450FMax : kind == 1 ? GLSLstd450SMax : GLSLstd450UMax);
        case Fn::Clamp:
            wide(1, t.rows); wide(2, t.rows);
            return ext(kind == 0 ? GLSLstd450FClamp : kind == 1 ? GLSLstd450SClamp : GLSLstd450UClamp, out, {a[0], a[1], a[2]});
        case Fn::Mix: wide(2, t.rows); return ext(GLSLstd450FMix, out, {a[0], a[1], a[2]});
        case Fn::MixBool: return emit(spv::OpSelect, out, {a[2], a[1], a[0]});
        case Fn::Step: wide(0, t.rows); return ext(GLSLstd450Step, out, {a[0], a[1]});
        case Fn::SmoothStep: wide(0, t.rows); wide(1, t.rows); return ext(GLSLstd450SmoothStep, out, {a[0], a[1], a[2]});
        case Fn::IsNan: return emit(spv::OpIsNan, out, {a[0]});
        case Fn::IsInf: return emit(spv::OpIsInf, out, {a[0]});
        case Fn::FloatBitsToInt: case Fn::FloatBitsToUint: case Fn::IntBitsToFloat: case Fn::UintBitsToFloat: return emit(spv::OpBitcast, out, {a[0]});
        case Fn::PackSnorm2x16: return x1(GLSLstd450PackSnorm2x16);
        case Fn::PackUnorm2x16: return x1(GLSLstd450PackUnorm2x16);
        case Fn::PackHalf2x16: return x1(GLSLstd450PackHalf2x16);
        case Fn::UnpackSnorm2x16: return x1(GLSLstd450UnpackSnorm2x16);
        case Fn::UnpackUnorm2x16: return x1(GLSLstd450UnpackUnorm2x16);
        case Fn::UnpackHalf2x16: return x1(GLSLstd450UnpackHalf2x16);
        case Fn::Length: return x1(GLSLstd450Length);
        case Fn::Distance: return ext(GLSLstd450Distance, out, {a[0], a[1]});
        case Fn::Dot: return emit(in.rows > 1 ? spv::OpDot : spv::OpFMul, out, {a[0], a[1]});
        case Fn::Cross: return ext(GLSLstd450Cross, out, {a[0], a[1]});
        case Fn::Normalize: return x1(GLSLstd450Normalize);
        case Fn::FaceForward: return ext(GLSLstd450FaceForward, out, {a[0], a[1], a[2]});
        case Fn::Reflect: return ext(GLSLstd450Reflect, out, {a[0], a[1]});
        case Fn::Refract: return ext(GLSLstd450Refract, out, {a[0], a[1], a[2]});
        case Fn::MatrixCompMult: {
            std::vector<Id> cols;
            const Id c = type(t.column());
            for (uint32_t k = 0; k < t.cols; ++k) cols.push_back(emit(spv::OpFMul, c, {extract(a[0], c, k), extract(a[1], c, k)}));
            return emit(spv::OpCompositeConstruct, out, cols);
        }
        case Fn::OuterProduct: return emit(spv::OpOuterProduct, out, {a[0], a[1]});
        case Fn::Transpose: return emit(spv::OpTranspose, out, {a[0]});
        case Fn::Determinant: return x1(GLSLstd450Determinant);
        case Fn::Inverse: return x1(GLSLstd450MatrixInverse);
        case Fn::LessThan: return test(spv::OpFOrdLessThan, spv::OpSLessThan, spv::OpULessThan);
        case Fn::LessThanEqual: return test(spv::OpFOrdLessThanEqual, spv::OpSLessThanEqual, spv::OpULessThanEqual);
        case Fn::GreaterThan: return test(spv::OpFOrdGreaterThan, spv::OpSGreaterThan, spv::OpUGreaterThan);
        case Fn::GreaterThanEqual: return test(spv::OpFOrdGreaterThanEqual, spv::OpSGreaterThanEqual, spv::OpUGreaterThanEqual);
        case Fn::Equal: return test(spv::OpFOrdEqual, spv::OpIEqual, spv::OpIEqual, spv::OpLogicalEqual);
        case Fn::NotEqual: return test(spv::OpFUnordNotEqual, spv::OpINotEqual, spv::OpINotEqual, spv::OpLogicalNotEqual);
        case Fn::Any: return emit(spv::OpAny, out, {a[0]});
        case Fn::All: return emit(spv::OpAll, out, {a[0]});
        case Fn::NotVec: return emit(spv::OpLogicalNot, out, {a[0]});
        case Fn::DFdx: return emit(spv::OpDPdx, out, {a[0]});
        case Fn::DFdy: {
            const Id d = emit(spv::OpDPdy, out, {a[0]}), s = push(1);
            return emit(t.rows > 1 ? spv::OpVectorTimesScalar : spv::OpFMul, out, {d, s});
        }
        case Fn::Fwidth: return emit(spv::OpFwidth, out, {a[0]});
        default: return 0;
    }
}

Id Generator::modf(const Expr& e) {
    const Id out = type(e.type), v = expr(*e.args[0]);
    const Place to = *place(*e.args[1]);
    const Id whole = ext(GLSLstd450Trunc, out, {v});
    store(to, whole);
    return emit(spv::OpFSub, out, {v, whole});
}

// --- textures --------------------------------------------------------------

// Which sampler an expression means: the name the program knows it by, through
// the parameters it was passed in.
Generator::Sampler Generator::sampler(const Expr& e) {
    switch (e.kind) {
        case Expr::Kind::Var: {
            if (e.var->storage == Storage::Uniform) return {e.var->name, 0, -1};
            for (size_t k = 0; k < in_->func->params.size(); ++k) {
                if (in_->func->params[k] != e.var) continue;
                Sampler s = in_->samplers[k];
                if (s.index) s.index = samplerIndex_.at(e.var);
                return s;
            }
            break;
        }
        case Expr::Kind::Comma: return sampler(*e.args.back());
        case Expr::Kind::Member: {
            Sampler s = sampler(*e.args[0]);
            s.name += "." + e.args[0]->type.def->fields[static_cast<size_t>(e.member)].name;
            return s;
        }
        case Expr::Kind::Index: {
            Sampler s = sampler(*e.args[0]);
            const Expr& i = *e.args[1];
            const bool constant = i.kind == Expr::Kind::Const;
            if (e.args[0]->type.basic == Basic::Sampler) {
                if (constant) s.fixed = i.value[0].i;
                else s.index = clampIndex(i, e.args[0]->type.array);
                return s;
            }
            if (!constant) throw CompileError{e.line, "[]", "structures with samplers can only be indexed by a constant"};
            s.name += "[" + std::to_string(i.value[0].i) + "]";
            return s;
        }
        default: break;
    }
    throw CompileError{e.line, "sampler", "this is not a sampler's name"};
}

Id Generator::sampledImage(const Expr& e) {
    const Sampler s = sampler(e);
    const Id t = m_.t_sampled_image(imageType(e.type));
    Id& v = samplerVars_[s.name];
    if (!v) {
        // How many there are is the variable's to say, not this use's.
        Type whole = e.type;
        Path path;
        const Var* root = nullptr;
        for (const Var* g : s_.globals)
            if (g->storage == Storage::Uniform && s.name.compare(0, g->name.size(), g->name) == 0 &&
                (s.name.size() == g->name.size() || s.name[g->name.size()] == '.' || s.name[g->name.size()] == '[')) root = g;
        if (s.index || s.fixed >= 0) {
            Type at = root->type;
            for (size_t k = root->name.size(); k < s.name.size();) {
                size_t end = s.name.find_first_of(".[", k + 1);
                if (end == std::string::npos) end = s.name.size();
                const std::string step = s.name.substr(k + 1, end - k - 1);
                if (s.name[k] == '[') at = at.element();
                else for (const Field& f : at.def->fields)
                    if (f.name == step) { at = f.type; break; }
                k = end;
            }
            whole = at;
        }
        const Id pointee = whole.isArray() ? m_.t_array(t, static_cast<uint32_t>(whole.array)) : t;
        v = global(pointee, spv::StorageClassUniformConstant);
        m_.decorate(v, spv::DecorationDescriptorSet, {0});
        m_.decorate(v, spv::DecorationBinding, {plan_.samplers.at(s.name)});
    }
    if (!s.index && s.fixed < 0) return emit(spv::OpLoad, t, {v});
    if (s.index) m_.add_capability(spv::CapabilitySampledImageArrayDynamicIndexing);
    const Id at = s.index ? s.index : u32(static_cast<uint32_t>(s.fixed));
    return emit(spv::OpLoad, t, {emit(spv::OpAccessChain, m_.t_pointer(spv::StorageClassUniformConstant, t), {v, at})});
}

Id Generator::texture(const Expr& e) {
    static constexpr uint8_t kInOrder[4] = {0, 1, 2, 3};
    const Type& s = e.args[0]->type;
    const Id out = type(e.type), f = m_.t_float(32);
    const Id image = sampledImage(*e.args[0]);
    if (e.fn != Fn::Texture) {
        const Id bare = emit(spv::OpImage, imageType(s), {image});
        if (e.fn == Fn::TextureSize) {
            m_.add_capability(spv::CapabilityImageQuery);
            return emit(spv::OpImageQuerySizeLod, out, {bare, expr(*e.args[1])});
        }
        Inst i(spv::OpImageFetch, out, 0);
        const Id at = expr(*e.args[1]), level = expr(*e.args[2]);
        i.id(bare).id(at).lit(spv::ImageOperandsLodMask | (e.texture.offset ? spv::ImageOperandsConstOffsetMask : 0)).id(level);
        if (e.texture.offset) i.id(expr(*e.args[3]));
        i.result = m_.new_id();
        const Id r = i.result;
        if (!dead_) fn_.blocks.back().insts.push_back(std::move(i));
        return r;
    }
    const TextureCall& how = e.texture;
    const int dims = s.dim == Dim::D2 ? 2 : 3;
    const Type given = e.args[1]->type;
    Id p = expr(*e.args[1]), ref = 0;
    Id at = given.rows == dims ? p : shuffle(p, dims, kInOrder, Basic::Float);
    if (s.shadow) ref = extract(p, f, static_cast<uint32_t>(dims));
    if (how.proj) {
        // The last component divides the others, the reference among them.
        const Id q = emit(spv::OpFDiv, f, {f32(1.0f), extract(p, f, given.rows - 1u)});
        at = emit(spv::OpVectorTimesScalar, type(vec(Basic::Float, dims)), {at, q});
        if (ref) ref = emit(spv::OpFMul, f, {ref, q});
    }
    size_t k = 2;
    uint32_t mask = 0;
    std::vector<Id> extra;
    const bool explicitLevel = how.lod || how.grad || s_.stage == Stage::Vertex;  // a vertex has no neighbours to choose by
    if (how.grad) {
        mask |= spv::ImageOperandsGradMask;
        extra.push_back(expr(*e.args[k++]));
        // y runs the other way in the image than in the window, not in the texture: as given.
        extra.push_back(expr(*e.args[k++]));
    } else if (explicitLevel) {
        mask |= spv::ImageOperandsLodMask;
        extra.push_back(how.lod ? expr(*e.args[k++]) : f32(0.0f));
    }
    const Id offset = how.offset ? expr(*e.args[k++]) : 0;
    if (how.bias) {
        mask |= spv::ImageOperandsBiasMask;
        extra.push_back(expr(*e.args[k++]));
    }
    if (offset) {
        mask |= spv::ImageOperandsConstOffsetMask;
        extra.push_back(offset);
    }
    const spv::Op op = s.shadow ? (explicitLevel ? spv::OpImageSampleDrefExplicitLod : spv::OpImageSampleDrefImplicitLod)
                                : (explicitLevel ? spv::OpImageSampleExplicitLod : spv::OpImageSampleImplicitLod);
    Inst i(op, out, m_.new_id());
    i.id(image).id(at);
    if (ref) i.id(ref);
    if (mask) i.lit(mask);
    for (const Id x : extra) i.id(x);
    const Id r = i.result;
    if (!dead_) fn_.blocks.back().insts.push_back(std::move(i));
    return r;
}

} // namespace bro::webgl::essl
