// The functions of textures. A load is brought inside the texture; a sample is
// where its sampler says, and a store outside does nothing, as Vulkan has it.

#include "webgpu/spirv/spirv_generator.h"

#include <spirv/unified1/GLSL.std.450.h>

namespace bro::webgpu::spirv {

namespace {

const Expr* operand(const Expr& e, int8_t at) { return at < 0 ? nullptr : e.args[static_cast<size_t>(at)]; }

} // namespace

const Var* Generator::handle(const Expr& e) const {
    const auto it = handed_.find(e.var);
    return it != handed_.end() ? it->second : e.var;
}

Id Generator::image(const Var& v) { return emit(spv::OpLoad, type(v.type), {handleVariable(v)}); }

Id Generator::sampled(Id image, const Type* t, Id sampler) {
    return emit(spv::OpSampledImage, m_.t_sampled_image(type(t)), {image, sampler});
}

Id Generator::texture(const Expr& e) {
    const Type* t = e.args[static_cast<size_t>(e.texture.texture)]->type;
    if (t->texture == TextureKind::External) return externalTexture(e);
    switch (e.fn) {
        case Fn::TextureDimensions:
        case Fn::TextureNumLayers:
        case Fn::TextureNumLevels:
        case Fn::TextureNumSamples: return textureQuery(e);
        case Fn::TextureLoad: return textureLoad(e);
        case Fn::TextureStore: return textureStore(e);
        default: return sample(e);
    }
}

// --- sizes -----------------------------------------------------------------------

/// Width, height and depth, as many as there are, and then the layers.
Id Generator::imageSize(Id image, const Type* t, Id level) {
    m_.add_capability(spv::CapabilityImageQuery);
    const int n = t->dim == TextureDim::D1 ? 1 : t->dim == TextureDim::D2 || t->dim == TextureDim::Cube ? 2 : 3;
    const Id size = type(vec(w_.types.u32(), n));
    if (t->texture == TextureKind::Sampled || t->texture == TextureKind::Depth || t->texture == TextureKind::External)
        return emit(spv::OpImageQuerySizeLod, size, {image, level});
    return emit(spv::OpImageQuerySize, size, {image});
}

/// A mip level that the texture has. `value` is that of `e`.
Id Generator::level(Id image, const Expr& e, Id value) {
    if (e.isConst() && !e.value[0].i) return u32(0);
    m_.add_capability(spv::CapabilityImageQuery);
    const Id u = type(w_.types.u32());
    const Id last = emit(spv::OpISub, u, {emit(spv::OpImageQueryLevels, u, {image}), u32(1)});
    return ext(GLSLstd450UMin, u, {bits(value, e.type), last});
}

Id Generator::textureQuery(const Expr& e) {
    const Var& v = *handle(*operand(e, e.texture.texture));
    const Type* t = v.type;
    const Expr* asked = operand(e, e.texture.level);
    const Id wanted = asked ? expr(*asked) : 0;
    const Id img = image(v);
    if (e.fn == Fn::TextureNumLevels || e.fn == Fn::TextureNumSamples) {
        m_.add_capability(spv::CapabilityImageQuery);
        return emit(e.fn == Fn::TextureNumLevels ? spv::OpImageQueryLevels : spv::OpImageQuerySamples, type(e.type), {img});
    }
    const Id size = imageSize(img, t, asked ? level(img, *asked, wanted) : u32(0));
    if (e.fn == Fn::TextureNumLayers) return extract(size, e.type, {2});
    return t->isArrayedTexture() ? shuffle(size, size, e.type, {0, 1}) : size;
}

// --- texels ----------------------------------------------------------------------

/// Whole coordinates, and the layer after them.
Id Generator::texel(const Expr& e, const std::vector<Id>& a, const Type*& t) {
    const Expr& coords = *operand(e, e.texture.coords);
    Id at = bits(a[static_cast<size_t>(e.texture.coords)], coords.type);
    t = vec(w_.types.u32(), coords.type->width());
    if (const Expr* layer = operand(e, e.texture.arrayIndex)) {
        t = vec(w_.types.u32(), coords.type->width() + 1);
        at = emit(spv::OpCompositeConstruct, type(t), {at, bits(a[static_cast<size_t>(e.texture.arrayIndex)], layer->type)});
    }
    return at;
}

std::vector<Id> Generator::textureArgs(const Expr& e) {
    std::vector<Id> a;
    for (const Expr* arg : e.args) a.push_back(arg->type->isHandle() ? 0 : expr(*arg));
    return a;
}

Id Generator::textureLoad(const Expr& e) {
    const TextureOperands& o = e.texture;
    const Var& v = *handle(*operand(e, o.texture));
    const Type* t = v.type;
    const std::vector<Id> a = textureArgs(e);
    const Type* ct = nullptr;
    Id at = texel(e, a, ct);
    const Id img = image(v), u = type(w_.types.u32()), c = type(ct);
    const Id lod = o.level >= 0 ? level(img, *operand(e, o.level), a[static_cast<size_t>(o.level)]) : u32(0);
    const Id last = emit(spv::OpISub, c, {imageSize(img, t, lod), number(ct, 1)});
    at = ext(GLSLstd450UMin, c, {at, last});

    const bool stored = t->texture == TextureKind::Storage;
    const Type* four = vec(t->element, 4);
    Inst read(stored ? spv::OpImageRead : spv::OpImageFetch, type(four));
    read.id(img).id(at);
    if (o.sampleIndex >= 0) {
        m_.add_capability(spv::CapabilityImageQuery);
        const Id most = emit(spv::OpISub, u, {emit(spv::OpImageQuerySamples, u, {img}), u32(1)});
        const Id which = bits(a[static_cast<size_t>(o.sampleIndex)], operand(e, o.sampleIndex)->type);
        read.lit(spv::ImageOperandsSampleMask).id(ext(GLSLstd450UMin, u, {which, most}));
    } else if (!stored) {
        read.lit(spv::ImageOperandsLodMask).id(lod);
    }
    const Id texels = put(std::move(read));
    return e.type->isScalar() ? extract(texels, e.type, {0}) : texels;
}

Id Generator::textureStore(const Expr& e) {
    const std::vector<Id> a = textureArgs(e);
    const Type* ct = nullptr;
    const Id at = texel(e, a, ct);
    effect(spv::OpImageWrite, {image(*handle(*operand(e, e.texture.texture))), at, a[static_cast<size_t>(e.texture.value)]});
    return 0;
}

// --- sampling --------------------------------------------------------------------

/// Coordinates that no filter goes past the edge from.
Id Generator::insideHalfTexel(Id image, const Type* t, Id uv) {
    const Type* two = vec(w_.types.f32(), 2);
    const Id f = type(two);
    const Id size = emit(spv::OpConvertUToF, f, {imageSize(image, t, u32(0))});
    const Id half = emit(spv::OpFDiv, f, {number(two, 0.5), size});
    return ext(GLSLstd450NClamp, f, {uv, half, emit(spv::OpFSub, f, {number(two, 1), half})});
}

Id Generator::sample(const Expr& e) {
    const TextureOperands& o = e.texture;
    const Var& v = *handle(*operand(e, o.texture));
    const Var& s = *handle(*operand(e, o.sampler));
    const Type* t = v.type;
    const Type* f32 = w_.types.f32();
    const std::vector<Id> a = textureArgs(e);
    const auto value = [&](int8_t i) { return a[static_cast<size_t>(i)]; };

    const Type* ct = operand(e, o.coords)->type;
    Id at = value(o.coords);
    if (const Expr* layer = operand(e, o.arrayIndex)) {
        ct = vec(f32, ct->width() + 1);
        at = emit(spv::OpCompositeConstruct, type(ct), {at, convert(value(o.arrayIndex), layer->type, f32)});
    }
    const Id img = image(v);
    if (e.fn == Fn::TextureSampleBaseClampToEdge) at = insideHalfTexel(img, t, at);

    uint32_t mask = 0;
    std::vector<Id> more;  // in the order of the mask's bits
    if (o.bias >= 0) {
        mask |= spv::ImageOperandsBiasMask;
        more.push_back(value(o.bias));
    }
    if (o.level >= 0) {
        mask |= spv::ImageOperandsLodMask;
        more.push_back(convert(value(o.level), operand(e, o.level)->type, f32));
    } else if (e.fn == Fn::TextureSampleCompareLevel || e.fn == Fn::TextureSampleBaseClampToEdge) {
        mask |= spv::ImageOperandsLodMask;
        more.push_back(m_.c_f32(0));
    }
    if (o.ddx >= 0) {
        mask |= spv::ImageOperandsGradMask;
        more.push_back(value(o.ddx));
        more.push_back(value(o.ddy));
    }
    if (o.offset >= 0) {
        mask |= spv::ImageOperandsConstOffsetMask;
        more.push_back(value(o.offset));
    }

    const bool isExplicit = (mask & (spv::ImageOperandsLodMask | spv::ImageOperandsGradMask)) != 0;
    spv::Op op = isExplicit ? spv::OpImageSampleExplicitLod : spv::OpImageSampleImplicitLod;
    const Type* rt = vec(t->element, 4);
    Id third = 0;
    switch (e.fn) {
        case Fn::TextureGather:
            op = spv::OpImageGather;
            third = u32(o.component >= 0 ? static_cast<uint32_t>(operand(e, o.component)->value[0].i) : 0u);
            break;
        case Fn::TextureGatherCompare:
            op = spv::OpImageDrefGather;
            third = value(o.depthRef);
            break;
        case Fn::TextureSampleCompare:
        case Fn::TextureSampleCompareLevel:
            op = isExplicit ? spv::OpImageSampleDrefExplicitLod : spv::OpImageSampleDrefImplicitLod;
            third = value(o.depthRef);
            rt = f32;
            break;
        default: break;
    }
    Inst inst(op, type(rt));
    inst.id(sampled(img, t, image(s))).id(at);
    if (third) inst.id(third);
    if (mask) {
        inst.lit(mask);
        for (const Id id : more) inst.id(id);
    }
    const Id result = put(std::move(inst));
    return rt->isVector() && e.type->isScalar() ? extract(result, e.type, {0}) : result;
}

// --- texture_external ------------------------------------------------------------

/// Where in the planes the visible picture's (u, v) is.
Id Generator::externalPlace(const External& x, Id uv) {
    const Type* f32 = w_.types.f32();
    const Type* four = vec(f32, 4);
    Place rows = x.params;
    member(rows, 1);
    const Id in = emit(spv::OpCompositeConstruct, type(four), {uv, m_.c_f32(1), m_.c_f32(0)});
    Id out[2] = {};
    for (uint32_t i = 0; i < 2; ++i) {
        Place row = rows;
        enter(row, {u32(i), true}, four);
        out[i] = emit(spv::OpDot, type(f32), {load(row), in});
    }
    return emit(spv::OpCompositeConstruct, type(vec(f32, 2)), {out[0], out[1]});
}

/// The colour of what the planes hold: (y, -, -, -) and (u, v, -, -).
Id Generator::externalColor(Id c0, Id c1, const External& x) {
    const Type* f32 = w_.types.f32();
    const Type* four = vec(f32, 4);
    const Id one = m_.c_f32(1);
    const Id yuv = emit(spv::OpCompositeConstruct, type(four), {extract(c0, f32, {0}), extract(c1, f32, {0}), extract(c1, f32, {1}), one});
    Place rows = x.params;
    member(rows, 0);
    Id rgb[3] = {};
    for (uint32_t i = 0; i < 3; ++i) {
        Place row = rows;
        enter(row, {u32(i), true}, four);
        rgb[i] = emit(spv::OpDot, type(f32), {load(row), yuv});
    }
    return emit(spv::OpCompositeConstruct, type(four), {rgb[0], rgb[1], rgb[2], one});
}

Id Generator::externalTexture(const Expr& e) {
    const TextureOperands& o = e.texture;
    const Var& v = *handle(*operand(e, o.texture));
    const External& x = external(v);
    const Type* words = vec(w_.types.u32(), 2);
    const Type* floats = vec(w_.types.f32(), 2);
    const Id u2 = type(words), f2 = type(floats);
    const auto visible = [&] {
        Place p = x.params;
        member(p, 2);
        return load(p);
    };
    if (e.fn == Fn::TextureDimensions) return visible();

    const std::vector<Id> a = textureArgs(e);
    Id uv = a[static_cast<size_t>(o.coords)];
    const bool isLoad = e.fn == Fn::TextureLoad;
    if (isLoad) {
        const Id size = visible();
        const Id last = emit(spv::OpISub, u2, {size, number(words, 1)});
        const Id at = ext(GLSLstd450UMin, u2, {bits(uv, operand(e, o.coords)->type), last});
        const Id middle = emit(spv::OpFAdd, f2, {emit(spv::OpConvertUToF, f2, {at}), number(floats, 0.5)});
        uv = emit(spv::OpFDiv, f2, {middle, emit(spv::OpConvertUToF, f2, {size})});
    } else {
        uv = ext(GLSLstd450NClamp, f2, {uv, number(floats, 0), number(floats, 1)});
    }
    uv = externalPlace(x, uv);

    const Type* four = vec(w_.types.f32(), 4);
    const Id color = type(four);
    const Id sampler = isLoad ? 0 : image(*handle(*operand(e, o.sampler)));
    const auto read = [&](Id plane) {
        const Id img = emit(spv::OpLoad, type(v.type), {plane});
        if (isLoad) {
            const Id size = emit(spv::OpConvertUToF, f2, {imageSize(img, v.type, u32(0))});
            const Id last = emit(spv::OpFSub, f2, {size, number(floats, 1)});
            const Id at = ext(GLSLstd450NClamp, f2, {emit(spv::OpFMul, f2, {uv, size}), number(floats, 0), last});
            return put(Inst(spv::OpImageFetch, color).id(img).id(emit(spv::OpConvertFToU, u2, {at})).lit(spv::ImageOperandsLodMask).id(u32(0)));
        }
        const Id at = insideHalfTexel(img, v.type, uv);
        return put(Inst(spv::OpImageSampleExplicitLod, color).id(sampled(img, v.type, sampler)).id(at).lit(spv::ImageOperandsLodMask).id(m_.c_f32(0)));
    };
    const Id first = read(x.plane0);
    Place planes = x.params;
    member(planes, 3);
    const Id two = emit(spv::OpIEqual, m_.t_bool(), {load(planes), u32(2)});
    const Id more = m_.new_id(), merge = m_.new_id();
    const Id from = here();
    selection(merge);
    branchIf(two, more, merge);
    begin(more);
    const Id made = externalColor(first, read(x.plane1), x);
    const Id last = here();
    branch(merge);
    begin(merge);
    return emit(spv::OpPhi, color, {first, from, made, last});
}

} // namespace bro::webgpu::spirv
