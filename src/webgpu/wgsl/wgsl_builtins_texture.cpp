// The built-in functions of textures: which take which textures, and in what
// order what follows the texture comes.

#include "webgpu/wgsl/wgsl_builtins.h"

namespace bro::webgpu::wgsl {

namespace {

// Takes a call's arguments one by one.
class Reader {
public:
    Reader(TypeTable& types, const std::vector<const Expr*>& args, BuiltinMatch& out) : types_(types), args_(args), out_(out) {}

    bool more() const { return out_.params.size() < args_.size(); }
    const Type* next() const { return more() ? args_[out_.params.size()]->type : nullptr; }

    bool take(int8_t& slot, const Type* wanted) {
        if (!more() || !wanted || conversionRank(next(), wanted) < 0) return false;
        slot = static_cast<int8_t>(out_.params.size());
        out_.params.push_back(wanted);
        return true;
    }
    bool takeFloats(int8_t& slot, int width) { return take(slot, types_.vec(types_.f32(), width)); }
    // Of either sign, as it is written; i32 for an abstract one.
    bool takeInts(int8_t& slot, int width) { return take(slot, types_.vec(types_.i32(), width)) || take(slot, types_.vec(types_.u32(), width)); }

private:
    TypeTable& types_;
    const std::vector<const Expr*>& args_;
    BuiltinMatch& out_;
};

int coordinates(TextureDim d) {
    return d == TextureDim::D1 ? 1 : d == TextureDim::D2 || d == TextureDim::D2Array ? 2 : 3;
}

} // namespace

std::optional<BuiltinMatch> matchTexture(TypeTable& types, Fn fn, const std::vector<const Expr*>& args) {
    BuiltinMatch out;
    out.fn = fn;
    TextureOperands& at = out.texture;
    Reader in(types, args, out);

    // The component of a gather comes before the texture.
    const bool gather = fn == Fn::TextureGather;
    if (gather && in.next() && !in.next()->isTexture() && !in.takeInts(at.component, 1)) return std::nullopt;
    const Type* t = in.next();
    if (!t || !t->isTexture()) return std::nullopt;
    in.take(at.texture, t);

    const TextureDim dim = t->dim;
    const TextureKind kind = t->texture;
    const int dims = coordinates(dim);
    const bool cube = dim == TextureDim::Cube || dim == TextureDim::CubeArray;
    const bool arrayed = t->isArrayedTexture();
    const bool sampled = kind == TextureKind::Sampled, depth = kind == TextureKind::Depth;
    const bool multisampled = kind == TextureKind::Multisampled || kind == TextureKind::DepthMultisampled;
    const bool storage = kind == TextureKind::Storage, external = kind == TextureKind::External;
    const bool floats = sampled && t->element->kind == TypeKind::F32;
    const auto done = [&](const Type* result) -> std::optional<BuiltinMatch> {
        if (in.more()) return std::nullopt;
        out.result = result;
        return std::move(out);
    };

    switch (fn) {
        case Fn::TextureDimensions:
            if (in.more() && !((sampled || depth) && in.takeInts(at.level, 1))) return std::nullopt;
            return done(types.vec(types.u32(), dim == TextureDim::D1 ? 1 : dim == TextureDim::D3 ? 3 : 2));
        case Fn::TextureNumLayers: return arrayed ? done(types.u32()) : std::nullopt;
        case Fn::TextureNumLevels: return sampled || depth ? done(types.u32()) : std::nullopt;
        case Fn::TextureNumSamples: return multisampled ? done(types.u32()) : std::nullopt;
        case Fn::TextureLoad:
            if (cube || (storage && t->access == Access::Write) || !in.takeInts(at.coords, dims)) return std::nullopt;
            if (arrayed && !in.takeInts(at.arrayIndex, 1)) return std::nullopt;
            if (multisampled && !in.takeInts(at.sampleIndex, 1)) return std::nullopt;
            if ((sampled || depth) && !in.takeInts(at.level, 1)) return std::nullopt;
            return done(t->isDepthTexture() ? types.f32() : types.vec(external ? types.f32() : t->element, 4));
        case Fn::TextureStore:
            if (!storage || t->access == Access::Read || !in.takeInts(at.coords, dims)) return std::nullopt;
            if (arrayed && !in.takeInts(at.arrayIndex, 1)) return std::nullopt;
            if (!in.take(at.value, types.vec(t->element, 4))) return std::nullopt;
            return done(types.basic(TypeKind::Void));
        default: break;
    }

    // The rest read through a sampler.
    const bool compares = fn == Fn::TextureGatherCompare || fn == Fn::TextureSampleCompare || fn == Fn::TextureSampleCompareLevel;
    if (!in.take(at.sampler, types.basic(compares ? TypeKind::SamplerComparison : TypeKind::Sampler))) return std::nullopt;
    if (fn == Fn::TextureSampleBaseClampToEdge) {
        if (!(external || (floats && dim == TextureDim::D2)) || !in.takeFloats(at.coords, 2)) return std::nullopt;
        return done(types.vec(types.f32(), 4));
    }
    const bool noD1 = gather || fn == Fn::TextureSampleBias || fn == Fn::TextureSampleGrad;
    const bool anyComponent = gather && sampled;
    if (compares ? !depth : !(floats || anyComponent || (depth && fn != Fn::TextureSampleBias && fn != Fn::TextureSampleGrad))) return std::nullopt;
    if ((noD1 && dim == TextureDim::D1) || (gather && (dim == TextureDim::D3 || sampled != (at.component >= 0)))) return std::nullopt;
    if (!in.takeFloats(at.coords, dims) || (arrayed && !in.takeInts(at.arrayIndex, 1))) return std::nullopt;
    if (compares && !in.takeFloats(at.depthRef, 1)) return std::nullopt;
    if (fn == Fn::TextureSampleBias && !in.takeFloats(at.bias, 1)) return std::nullopt;
    if (fn == Fn::TextureSampleGrad && !(in.takeFloats(at.ddx, dims) && in.takeFloats(at.ddy, dims))) return std::nullopt;
    if (fn == Fn::TextureSampleLevel && !(depth ? in.takeInts(at.level, 1) : in.takeFloats(at.level, 1))) return std::nullopt;
    if (in.more() && (cube || dim == TextureDim::D1 || !in.take(at.offset, types.vec(types.i32(), dims)))) return std::nullopt;
    if (gather || fn == Fn::TextureGatherCompare) return done(types.vec(sampled ? t->element : types.f32(), 4));
    return done(depth ? types.f32() : types.vec(types.f32(), 4));
}

} // namespace bro::webgpu::wgsl
