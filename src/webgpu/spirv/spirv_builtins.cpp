// The built-in functions, but for those of textures (spirv_textures.cpp).

#include "webgpu/spirv/spirv_generator.h"

#include <spirv/unified1/GLSL.std.450.h>

#include <algorithm>

namespace bro::webgpu::spirv {

namespace {

// The functions of floats that GLSL's instructions have as WGSL does; 0 for another.
uint32_t sameInGlsl(Fn fn) {
    switch (fn) {
        case Fn::Acos: return GLSLstd450Acos;
        case Fn::Acosh: return GLSLstd450Acosh;
        case Fn::Asin: return GLSLstd450Asin;
        case Fn::Asinh: return GLSLstd450Asinh;
        case Fn::Atan: return GLSLstd450Atan;
        case Fn::Atanh: return GLSLstd450Atanh;
        case Fn::Atan2: return GLSLstd450Atan2;
        case Fn::Ceil: return GLSLstd450Ceil;
        case Fn::Cos: return GLSLstd450Cos;
        case Fn::Cosh: return GLSLstd450Cosh;
        case Fn::Cross: return GLSLstd450Cross;
        case Fn::Degrees: return GLSLstd450Degrees;
        case Fn::Determinant: return GLSLstd450Determinant;
        case Fn::Distance: return GLSLstd450Distance;
        case Fn::Exp: return GLSLstd450Exp;
        case Fn::Exp2: return GLSLstd450Exp2;
        case Fn::FaceForward: return GLSLstd450FaceForward;
        case Fn::Floor: return GLSLstd450Floor;
        case Fn::Fma: return GLSLstd450Fma;
        case Fn::Fract: return GLSLstd450Fract;
        case Fn::Frexp: return GLSLstd450FrexpStruct;
        case Fn::InverseSqrt: return GLSLstd450InverseSqrt;
        case Fn::Ldexp: return GLSLstd450Ldexp;
        case Fn::Length: return GLSLstd450Length;
        case Fn::Log: return GLSLstd450Log;
        case Fn::Log2: return GLSLstd450Log2;
        case Fn::Modf: return GLSLstd450ModfStruct;
        case Fn::Normalize: return GLSLstd450Normalize;
        case Fn::Pow: return GLSLstd450Pow;
        case Fn::Radians: return GLSLstd450Radians;
        case Fn::Reflect: return GLSLstd450Reflect;
        case Fn::Refract: return GLSLstd450Refract;
        case Fn::Round: return GLSLstd450RoundEven;
        case Fn::Sin: return GLSLstd450Sin;
        case Fn::Sinh: return GLSLstd450Sinh;
        case Fn::Sqrt: return GLSLstd450Sqrt;
        case Fn::Step: return GLSLstd450Step;
        case Fn::Tan: return GLSLstd450Tan;
        case Fn::Tanh: return GLSLstd450Tanh;
        case Fn::Trunc: return GLSLstd450Trunc;
        case Fn::Pack4x8Snorm: return GLSLstd450PackSnorm4x8;
        case Fn::Pack4x8Unorm: return GLSLstd450PackUnorm4x8;
        case Fn::Pack2x16Snorm: return GLSLstd450PackSnorm2x16;
        case Fn::Pack2x16Unorm: return GLSLstd450PackUnorm2x16;
        case Fn::Pack2x16Float: return GLSLstd450PackHalf2x16;
        case Fn::Unpack4x8Snorm: return GLSLstd450UnpackSnorm4x8;
        case Fn::Unpack4x8Unorm: return GLSLstd450UnpackUnorm4x8;
        case Fn::Unpack2x16Snorm: return GLSLstd450UnpackSnorm2x16;
        case Fn::Unpack2x16Unorm: return GLSLstd450UnpackUnorm2x16;
        case Fn::Unpack2x16Float: return GLSLstd450UnpackHalf2x16;
        default: return 0;
    }
}

bool allConst(const Expr& e, size_t from) {
    return std::all_of(e.args.begin() + static_cast<std::ptrdiff_t>(from), e.args.end(), [](const Expr* a) { return a->isConst(); });
}

} // namespace

Id Generator::builtin(const Expr& e) {
    if (e.fn >= Fn::SubgroupAdd) return subgroup(e);
    if (e.fn >= Fn::TextureDimensions) return texture(e);
    if (e.fn >= Fn::AtomicLoad && e.fn <= Fn::AtomicCompareExchangeWeak) return atomic(e);
    switch (e.fn) {
        case Fn::StorageBarrier: barrier(spv::MemorySemanticsUniformMemoryMask); return 0;
        case Fn::TextureBarrier: barrier(spv::MemorySemanticsImageMemoryMask); return 0;
        case Fn::WorkgroupBarrier: barrier(spv::MemorySemanticsWorkgroupMemoryMask); return 0;
        case Fn::ArrayLength: return arrayLength(place(*e.args[0]));
        case Fn::WorkgroupUniformLoad: {
            const Place p = place(*e.args[0]);
            barrier(spv::MemorySemanticsWorkgroupMemoryMask);
            const Id v = p.type->kind == TypeKind::Atomic
                             ? emit(spv::OpAtomicLoad, type(e.type), {pointer(p), u32(spv::ScopeWorkgroup), u32(spv::MemorySemanticsMaskNone)})
                             : load(p);
            barrier(spv::MemorySemanticsWorkgroupMemoryMask);
            return v;
        }
        case Fn::Pack4xI8:
        case Fn::Pack4xU8:
        case Fn::Pack4xI8Clamp:
        case Fn::Pack4xU8Clamp:
        case Fn::Unpack4xI8:
        case Fn::Unpack4xU8:
        case Fn::Dot4U8Packed:
        case Fn::Dot4I8Packed: return packing(e);
        default: break;
    }

    std::vector<Id> a;
    for (const Expr* arg : e.args) a.push_back(expr(*arg));
    const Type* of = e.args[0]->type;
    const Type* rt = e.type;
    const Id t = type(rt);
    const TypeKind kind = of->scalar->kind;
    const bool isFloat = of->scalar->isFloat(), isSigned = kind == TypeKind::I32;
    if (isFloat && of->isScalar()) {
        if (e.fn == Fn::Length) return ext(GLSLstd450FAbs, t, {a[0]});
        if (e.fn == Fn::Distance) return ext(GLSLstd450FAbs, t, {emit(spv::OpFSub, t, {a[0], a[1]})});
    }
    if (const uint32_t which = sameInGlsl(e.fn)) {
        if (a.size() == 1) return ext(which, t, {a[0]});
        if (a.size() == 2) return ext(which, t, {a[0], a[1]});
        return ext(which, t, {a[0], a[1], a[2]});
    }

    switch (e.fn) {
        case Fn::All: return of->isScalar() ? a[0] : emit(spv::OpAll, t, {a[0]});
        case Fn::Any: return of->isScalar() ? a[0] : emit(spv::OpAny, t, {a[0]});
        case Fn::Select: return emit(spv::OpSelect, t, {a[2], a[1], a[0]});
        case Fn::Abs: return isFloat ? ext(GLSLstd450FAbs, t, {a[0]}) : isSigned ? ext(GLSLstd450SAbs, t, {a[0]}) : a[0];
        case Fn::Sign: return ext(isFloat ? GLSLstd450FSign : GLSLstd450SSign, t, {a[0]});
        case Fn::Max: return ext(isFloat ? GLSLstd450FMax : isSigned ? GLSLstd450SMax : GLSLstd450UMax, t, {a[0], a[1]});
        case Fn::Min: return ext(isFloat ? GLSLstd450FMin : isSigned ? GLSLstd450SMin : GLSLstd450UMin, t, {a[0], a[1]});
        case Fn::Clamp: {
            // The instruction is undefined where low is above high.
            if (isFloat && allConst(e, 1)) return ext(GLSLstd450FClamp, t, {a[0], a[1], a[2]});
            const Id low = ext(isFloat ? GLSLstd450FMax : isSigned ? GLSLstd450SMax : GLSLstd450UMax, t, {a[0], a[1]});
            return ext(isFloat ? GLSLstd450FMin : isSigned ? GLSLstd450SMin : GLSLstd450UMin, t, {low, a[2]});
        }
        case Fn::Saturate: return ext(GLSLstd450NClamp, t, {a[0], number(rt, 0), number(rt, 1)});
        case Fn::Mix: return ext(GLSLstd450FMix, t, {a[0], a[1], widen(a[2], e.args[2]->type, rt)});
        case Fn::SmoothStep: {
            const auto rises = [&] {
                if (!e.args[0]->isConst() || !e.args[1]->isConst()) return false;
                for (size_t i = 0; i < e.args[0]->value.size(); ++i)
                    if (!(e.args[0]->value[i].f < e.args[1]->value[i].f)) return false;
                return true;
            };
            if (rises()) return ext(GLSLstd450SmoothStep, t, {a[0], a[1], a[2]});
            const Id over = emit(spv::OpFSub, t, {a[2], a[0]});
            const Id range = emit(spv::OpFSub, t, {a[1], a[0]});
            const Id x = ext(GLSLstd450NClamp, t, {emit(spv::OpFDiv, t, {over, range}), number(rt, 0), number(rt, 1)});
            const Id bend = emit(spv::OpFSub, t, {number(rt, 3), emit(spv::OpFMul, t, {number(rt, 2), x})});
            return emit(spv::OpFMul, t, {emit(spv::OpFMul, t, {x, x}), bend});
        }
        case Fn::Dot: return isFloat ? emit(spv::OpDot, t, {a[0], a[1]}) : addUp(emit(spv::OpIMul, type(of), {a[0], a[1]}), of);
        case Fn::Transpose: return emit(spv::OpTranspose, t, {a[0]});
        case Fn::QuantizeToF16: return emit(spv::OpQuantizeToF16, t, {a[0]});

        // Finding a bit gives -1 where there is none.
        case Fn::CountLeadingZeros: return emit(spv::OpISub, t, {number(rt, 31), ext(GLSLstd450FindUMsb, t, {a[0]})});
        case Fn::CountTrailingZeros: return ext(GLSLstd450UMin, t, {ext(GLSLstd450FindILsb, t, {a[0]}), number(rt, 32)});
        case Fn::CountOneBits: return emit(spv::OpBitCount, t, {a[0]});
        case Fn::FirstLeadingBit: return ext(isSigned ? GLSLstd450FindSMsb : GLSLstd450FindUMsb, t, {a[0]});
        case Fn::FirstTrailingBit: return ext(GLSLstd450FindILsb, t, {a[0]});
        case Fn::ReverseBits: return emit(spv::OpBitReverse, t, {a[0]});
        case Fn::ExtractBits:
        case Fn::InsertBits: {
            const size_t at = e.fn == Fn::ExtractBits ? 1 : 2;
            Id offset = a[at], count = a[at + 1];
            if (!allConst(e, at)) {
                const Id u = type(w_.types.u32());
                offset = ext(GLSLstd450UMin, u, {offset, u32(32)});
                count = ext(GLSLstd450UMin, u, {count, emit(spv::OpISub, u, {u32(32), offset})});
            }
            if (e.fn == Fn::InsertBits) return emit(spv::OpBitFieldInsert, t, {a[0], a[1], offset, count});
            return emit(isSigned ? spv::OpBitFieldSExtract : spv::OpBitFieldUExtract, t, {a[0], offset, count});
        }

        case Fn::Dpdx: return emit(spv::OpDPdx, t, {a[0]});
        case Fn::Dpdy: return emit(spv::OpDPdy, t, {a[0]});
        case Fn::Fwidth: return emit(spv::OpFwidth, t, {a[0]});
        default: break;
    }
    m_.add_capability(spv::CapabilityDerivativeControl);
    switch (e.fn) {
        case Fn::DpdxCoarse: return emit(spv::OpDPdxCoarse, t, {a[0]});
        case Fn::DpdxFine: return emit(spv::OpDPdxFine, t, {a[0]});
        case Fn::DpdyCoarse: return emit(spv::OpDPdyCoarse, t, {a[0]});
        case Fn::DpdyFine: return emit(spv::OpDPdyFine, t, {a[0]});
        case Fn::FwidthCoarse: return emit(spv::OpFwidthCoarse, t, {a[0]});
        default: return emit(spv::OpFwidthFine, t, {a[0]});
    }
}

// --- bytes in a word -------------------------------------------------------------

Id Generator::addUp(Id v, const Type* t) {
    const Id s = type(t->element);
    Id sum = extract(v, t->element, {0});
    for (uint32_t i = 1; i < t->rows; ++i) sum = emit(spv::OpIAdd, s, {sum, extract(v, t->element, {i})});
    return sum;
}

Id Generator::bytes(Id word, bool isSigned) {
    const Type* words = vec(w_.types.u32(), 4);
    const Id all = splat(word, words), u = type(words);
    if (!isSigned) {
        const Id places = m_.c_composite(u, {u32(0), u32(8), u32(16), u32(24)});
        return emit(spv::OpBitwiseAnd, u, {emit(spv::OpShiftRightLogical, u, {all, places}), number(words, 255)});
    }
    const Type* ints = vec(w_.types.i32(), 4);
    const Id places = m_.c_composite(u, {u32(24), u32(16), u32(8), u32(0)});
    const Id high = emit(spv::OpShiftLeftLogical, type(ints), {bitcast(all, words, ints), places});
    return emit(spv::OpShiftRightArithmetic, type(ints), {high, number(words, 24)});
}

Id Generator::packing(const Expr& e) {
    const Id a = expr(*e.args[0]);
    const Type* words = vec(w_.types.u32(), 4);
    const Type* ints = vec(w_.types.i32(), 4);
    switch (e.fn) {
        case Fn::Unpack4xI8: return bytes(a, true);
        case Fn::Unpack4xU8: return bytes(a, false);
        case Fn::Dot4U8Packed:
        case Fn::Dot4I8Packed: {
            const bool isSigned = e.fn == Fn::Dot4I8Packed;
            const Type* t = isSigned ? ints : words;
            const Id b = expr(*e.args[1]);
            const Id x = bytes(a, isSigned), y = bytes(b, isSigned);
            return addUp(emit(spv::OpIMul, type(t), {x, y}), t);
        }
        default: break;
    }
    Id v = a;
    if (e.fn == Fn::Pack4xI8Clamp) v = ext(GLSLstd450SClamp, type(ints), {v, number(ints, -128), number(ints, 127)});
    if (e.fn == Fn::Pack4xU8Clamp) v = ext(GLSLstd450UMin, type(words), {v, number(words, 255)});
    v = bits(v, e.args[0]->type);
    const Id u = type(words);
    if (e.fn != Fn::Pack4xU8Clamp) v = emit(spv::OpBitwiseAnd, u, {v, number(words, 255)});
    return addUp(emit(spv::OpShiftLeftLogical, u, {v, m_.c_composite(u, {u32(0), u32(8), u32(16), u32(24)})}), words);
}

// --- memory that is shared -------------------------------------------------------

void Generator::barrier(uint32_t memory) {
    const Id scope = u32(spv::ScopeWorkgroup);
    effect(spv::OpControlBarrier, {scope, scope, u32(memory | spv::MemorySemanticsAcquireReleaseMask)});
}

Id Generator::atomic(const Expr& e) {
    const Place p = place(*e.args[0]);
    const Type* held = p.type->element;
    const Id t = type(held);
    const bool isSigned = held->kind == TypeKind::I32;
    std::vector<Id> a;
    for (size_t i = 1; i < e.args.size(); ++i) a.push_back(expr(*e.args[i]));
    const Id at = pointer(p);
    const Id scope = u32(p.storage == spv::StorageClassWorkgroup ? spv::ScopeWorkgroup : spv::ScopeDevice);
    const Id relaxed = u32(spv::MemorySemanticsMaskNone);
    const auto change = [&](spv::Op op) { return emit(op, t, {at, scope, relaxed, a[0]}); };
    switch (e.fn) {
        case Fn::AtomicLoad: return emit(spv::OpAtomicLoad, t, {at, scope, relaxed});
        case Fn::AtomicStore: effect(spv::OpAtomicStore, {at, scope, relaxed, a[0]}); return 0;
        case Fn::AtomicAdd: return change(spv::OpAtomicIAdd);
        case Fn::AtomicSub: return change(spv::OpAtomicISub);
        case Fn::AtomicMax: return change(isSigned ? spv::OpAtomicSMax : spv::OpAtomicUMax);
        case Fn::AtomicMin: return change(isSigned ? spv::OpAtomicSMin : spv::OpAtomicUMin);
        case Fn::AtomicAnd: return change(spv::OpAtomicAnd);
        case Fn::AtomicOr: return change(spv::OpAtomicOr);
        case Fn::AtomicXor: return change(spv::OpAtomicXor);
        case Fn::AtomicExchange: return change(spv::OpAtomicExchange);
        default: break;
    }
    // Compared with a[0], and made a[1].
    const Id old = emit(spv::OpAtomicCompareExchange, t, {at, scope, relaxed, relaxed, a[1], a[0]});
    return emit(spv::OpCompositeConstruct, type(e.type), {old, emit(spv::OpIEqual, m_.t_bool(), {old, a[0]})});
}

// --- subgroups -------------------------------------------------------------------

Id Generator::subgroup(const Expr& e) {
    m_.add_capability(spv::CapabilityGroupNonUniform);
    const Id scope = u32(spv::ScopeSubgroup), t = type(e.type);
    std::vector<Id> a;
    for (const Expr* arg : e.args) a.push_back(expr(*arg));
    const TypeKind kind = e.args.empty() ? TypeKind::Bool : e.args[0]->type->scalar->kind;
    const bool isFloat = kind == TypeKind::F32 || kind == TypeKind::F16, isSigned = kind == TypeKind::I32;

    const auto over = [&](spv::Op op, spv::GroupOperation how) {
        m_.add_capability(spv::CapabilityGroupNonUniformArithmetic);
        return put(Inst(op, t).id(scope).lit(how).id(a[0]));
    };
    const auto with = [&](spv::Capability needs, spv::Op op, Id second) {
        m_.add_capability(needs);
        return second ? emit(op, t, {scope, a[0], second}) : emit(op, t, {scope, a[0]});
    };
    // Which invocation, or how far off.
    const auto which = [&] { return bits(a[1], e.args[1]->type); };
    const spv::Op add = isFloat ? spv::OpGroupNonUniformFAdd : spv::OpGroupNonUniformIAdd;
    const spv::Op mul = isFloat ? spv::OpGroupNonUniformFMul : spv::OpGroupNonUniformIMul;
    const auto shuffle = spv::CapabilityGroupNonUniformShuffle, relative = spv::CapabilityGroupNonUniformShuffleRelative;
    const auto ballot = spv::CapabilityGroupNonUniformBallot, quad = spv::CapabilityGroupNonUniformQuad;
    switch (e.fn) {
        case Fn::SubgroupAdd: return over(add, spv::GroupOperationReduce);
        case Fn::SubgroupExclusiveAdd: return over(add, spv::GroupOperationExclusiveScan);
        case Fn::SubgroupInclusiveAdd: return over(add, spv::GroupOperationInclusiveScan);
        case Fn::SubgroupMul: return over(mul, spv::GroupOperationReduce);
        case Fn::SubgroupExclusiveMul: return over(mul, spv::GroupOperationExclusiveScan);
        case Fn::SubgroupInclusiveMul: return over(mul, spv::GroupOperationInclusiveScan);
        case Fn::SubgroupAnd: return over(spv::OpGroupNonUniformBitwiseAnd, spv::GroupOperationReduce);
        case Fn::SubgroupOr: return over(spv::OpGroupNonUniformBitwiseOr, spv::GroupOperationReduce);
        case Fn::SubgroupXor: return over(spv::OpGroupNonUniformBitwiseXor, spv::GroupOperationReduce);
        case Fn::SubgroupMax:
            return over(isFloat ? spv::OpGroupNonUniformFMax : isSigned ? spv::OpGroupNonUniformSMax : spv::OpGroupNonUniformUMax, spv::GroupOperationReduce);
        case Fn::SubgroupMin:
            return over(isFloat ? spv::OpGroupNonUniformFMin : isSigned ? spv::OpGroupNonUniformSMin : spv::OpGroupNonUniformUMin, spv::GroupOperationReduce);
        case Fn::SubgroupAll: return with(spv::CapabilityGroupNonUniformVote, spv::OpGroupNonUniformAll, 0);
        case Fn::SubgroupAny: return with(spv::CapabilityGroupNonUniformVote, spv::OpGroupNonUniformAny, 0);
        case Fn::SubgroupElect: return emit(spv::OpGroupNonUniformElect, t, {scope});
        case Fn::SubgroupBallot: return with(ballot, spv::OpGroupNonUniformBallot, 0);
        case Fn::SubgroupBroadcast: return with(ballot, spv::OpGroupNonUniformBroadcast, which());
        case Fn::SubgroupBroadcastFirst: return with(ballot, spv::OpGroupNonUniformBroadcastFirst, 0);
        case Fn::SubgroupShuffle: return with(shuffle, spv::OpGroupNonUniformShuffle, which());
        case Fn::SubgroupShuffleXor: return with(shuffle, spv::OpGroupNonUniformShuffleXor, which());
        case Fn::SubgroupShuffleUp: return with(relative, spv::OpGroupNonUniformShuffleUp, which());
        case Fn::SubgroupShuffleDown: return with(relative, spv::OpGroupNonUniformShuffleDown, which());
        case Fn::QuadBroadcast: return with(quad, spv::OpGroupNonUniformQuadBroadcast, which());
        case Fn::QuadSwapX: return with(quad, spv::OpGroupNonUniformQuadSwap, u32(0));
        case Fn::QuadSwapY: return with(quad, spv::OpGroupNonUniformQuadSwap, u32(1));
        default: return with(quad, spv::OpGroupNonUniformQuadSwap, u32(2));
    }
}

} // namespace bro::webgpu::spirv
