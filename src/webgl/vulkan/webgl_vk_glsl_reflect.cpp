#include "webgl/vulkan/webgl_vk_glsl_internal.h"

#include <glslang/Include/Types.h>
#include <glslang/MachineIndependent/localintermediate.h>

#include <algorithm>
#include <charconv>

namespace bro::webgl::vk::glsl::detail {

namespace {

// std140 stride of an array element of a default-block value (glslang's
// reflection reports the tightly packed one for the default block).
uint32_t std140ArrayStride(GLenum type) {
    const TypeInfo t = typeInfo(type);
    return t.isMatrix() ? 16u * t.columns : 16u;
}

// The GL type enum of a varying's type (its element type, for an array);
// 0 for what transform feedback cannot capture (bools; a whole struct is
// captured member by member, by name).
GLenum glTypeOf(const glslang::TType& type) {
    const glslang::TBasicType basic = type.getBasicType();
    if (type.isMatrix()) {
        if (basic != glslang::EbtFloat) return 0;
        static const GLenum kMatrices[3][3] = {
            {GL_FLOAT_MAT2, GL_FLOAT_MAT2x3, GL_FLOAT_MAT2x4},
            {GL_FLOAT_MAT3x2, GL_FLOAT_MAT3, GL_FLOAT_MAT3x4},
            {GL_FLOAT_MAT4x2, GL_FLOAT_MAT4x3, GL_FLOAT_MAT4},
        };
        return kMatrices[type.getMatrixCols() - 2][type.getMatrixRows() - 2];
    }
    const int n = std::max(1, type.getVectorSize()) - 1;
    static const GLenum kFloat[] = {GL_FLOAT, GL_FLOAT_VEC2, GL_FLOAT_VEC3, GL_FLOAT_VEC4};
    static const GLenum kInt[] = {GL_INT, GL_INT_VEC2, GL_INT_VEC3, GL_INT_VEC4};
    static const GLenum kUint[] = {GL_UNSIGNED_INT, GL_UNSIGNED_INT_VEC2, GL_UNSIGNED_INT_VEC3, GL_UNSIGNED_INT_VEC4};
    switch (basic) {
        case glslang::EbtFloat: return kFloat[n];
        case glslang::EbtInt: return kInt[n];
        case glslang::EbtUint: return kUint[n];
        default: return 0;
    }
}

// What a transform feedback name designates: a vertex output, a member of
// one (`s.member`, nested), or one element of an array (`a[2]`,
// `s.list[1].x`). `elementOf` says `type` is an array the name took one
// element of, so it captures as that element. False if it names nothing.
struct FeedbackTarget {
    const glslang::TType* type = nullptr;
    bool elementOf = false;
};

bool resolveFeedbackName(const std::string& name,
                         const std::unordered_map<std::string, const glslang::TType*>& outputs,
                         FeedbackTarget& out) {
    size_t i = name.find_first_of(".[");
    auto it = outputs.find(name.substr(0, i));
    if (it == outputs.end()) return false;
    out = {it->second, false};
    while (i < name.size()) {
        if (name[i] == '[') {
            const size_t close = name.find(']', i);
            if (close == std::string::npos || close == i + 1 || !out.type->isArray() || out.elementOf) return false;
            const std::string digits = name.substr(i + 1, close - i - 1);
            unsigned long idx = 0;
            const auto [ptr, ec] = std::from_chars(digits.data(), digits.data() + digits.size(), idx);
            if (ec != std::errc{} || ptr != digits.data() + digits.size() ||
                idx >= static_cast<unsigned long>(std::max(0, out.type->getOuterArraySize())))
                return false;
            out.elementOf = true;
            i = close + 1;
        } else {
            // A member of a struct (or of the element of an array of them).
            if (!out.type->isStruct() || (out.type->isArray() && !out.elementOf)) return false;
            const size_t end = name.find_first_of(".[", i + 1);
            const std::string field = name.substr(i + 1, end == std::string::npos ? std::string::npos : end - i - 1);
            const glslang::TType* member = nullptr;
            for (const glslang::TTypeLoc& loc : *out.type->getStruct())
                if (loc.type->getFieldName().c_str() == field) member = loc.type;
            if (!member) return false;
            out = {member, false};
            i = end == std::string::npos ? name.size() : end;
        }
    }
    return true;
}

} // namespace

std::vector<DeclaredInput> declaredInputs(glslang::TShader& vs) {
    std::vector<DeclaredInput> out;
    const glslang::TIntermediate* im = vs.getIntermediate();
    TIntermNode* rootNode = im ? im->getTreeRoot() : nullptr;
    glslang::TIntermAggregate* root = rootNode ? rootNode->getAsAggregate() : nullptr;
    if (!root) return out;
    for (TIntermNode* node : root->getSequence()) {
        glslang::TIntermAggregate* agg = node->getAsAggregate();
        if (!agg || agg->getOp() != glslang::EOpLinkerObjects) continue;
        for (TIntermNode* obj : agg->getSequence()) {
            glslang::TIntermSymbol* sym = obj->getAsSymbolNode();
            if (!sym || sym->getQualifier().storage != glslang::EvqVaryingIn) continue;
            const glslang::TQualifier& q = sym->getQualifier();
            out.push_back({userName(sym->getName().c_str()), q.hasLocation() ? static_cast<int>(q.layoutLocation) : -1});
        }
    }
    return out;
}

// Place the active attributes: source locations first, then
// bindAttribLocation, then, in declaration order, the lowest free run of
// locations.
bool placeAttributes(glslang::TProgram& program, const std::vector<DeclaredInput>& declared,
                     const std::unordered_map<std::string, GLuint>& bound, const Limits& limits,
                     ProgramInterface& iface, std::string& log) {
    struct Pending {
        VkAttribInfo info;
        uint32_t slots = 1;
    };
    std::vector<Pending> attribs;
    for (int i = 0; i < program.getNumPipeInputs(); ++i) {
        const glslang::TObjectReflection& in = program.getPipeInput(i);
        if (!(in.stages & EShLangVertexMask) || in.name.rfind("gl_", 0) == 0) continue;
        Pending p;
        p.info.name = userName(in.name);
        p.info.type = static_cast<GLenum>(in.glDefineType);
        const glslang::TType* type = in.getType();
        p.info.size = (type && type->isArray()) ? std::max(1, type->getOuterArraySize()) : 1;
        p.slots = static_cast<uint32_t>(p.info.size) * typeInfo(p.info.type).columns;
        attribs.push_back(p);
    }
    auto declIndex = [&](const std::string& name) {
        for (size_t i = 0; i < declared.size(); ++i)
            if (declared[i].name == name) return i;
        return declared.size();
    };
    std::stable_sort(attribs.begin(), attribs.end(), [&](const Pending& a, const Pending& b) {
        return declIndex(a.info.name) < declIndex(b.info.name);
    });

    std::vector<int> owner(limits.maxVertexAttribs, -1);
    auto claim = [&](size_t index, uint32_t loc) -> bool {
        const Pending& p = attribs[index];
        if (loc + p.slots > limits.maxVertexAttribs) {
            log += "ERROR: attribute '" + p.info.name + "' does not fit below MAX_VERTEX_ATTRIBS\n";
            return false;
        }
        for (uint32_t s = 0; s < p.slots; ++s) {
            if (owner[loc + s] >= 0) {
                log += "ERROR: attributes '" + attribs[static_cast<size_t>(owner[loc + s])].info.name +
                       "' and '" + p.info.name + "' alias location " + std::to_string(loc + s) + "\n";
                return false;
            }
            owner[loc + s] = static_cast<int>(index);
        }
        attribs[index].info.location = static_cast<GLint>(loc);
        return true;
    };
    for (size_t i = 0; i < attribs.size(); ++i) {
        const size_t d = declIndex(attribs[i].info.name);
        if (d < declared.size() && declared[d].location >= 0)
            if (!claim(i, static_cast<uint32_t>(declared[d].location))) return false;
    }
    for (size_t i = 0; i < attribs.size(); ++i) {
        if (attribs[i].info.location >= 0) continue;
        if (auto it = bound.find(attribs[i].info.name); it != bound.end())
            if (!claim(i, it->second)) return false;
    }
    for (size_t i = 0; i < attribs.size(); ++i) {
        if (attribs[i].info.location >= 0) continue;
        uint32_t loc = 0;
        for (; loc + attribs[i].slots <= limits.maxVertexAttribs; ++loc) {
            bool free = true;
            for (uint32_t s = 0; s < attribs[i].slots && free; ++s) free = owner[loc + s] < 0;
            if (free) break;
        }
        if (!claim(i, loc)) return false;
    }

    for (const Pending& p : attribs) {
        const TypeInfo t = typeInfo(p.info.type);
        VkVertexInput::Kind kind = VkVertexInput::Kind::Float;
        if (t.kind == TypeInfo::Kind::Int) kind = VkVertexInput::Kind::Int;
        if (t.kind == TypeInfo::Kind::Uint) kind = VkVertexInput::Kind::Uint;
        for (uint32_t s = 0; s < p.slots; ++s)
            iface.vertexInputs.push_back({static_cast<uint32_t>(p.info.location) + s, kind});
        iface.attribs.push_back(p.info);
    }
    std::sort(iface.vertexInputs.begin(), iface.vertexInputs.end(),
              [](const VkVertexInput& a, const VkVertexInput& b) { return a.location < b.location; });
    return true;
}

void reflectUniforms(glslang::TProgram& program, ProgramInterface& iface) {
    // GL's uniform blocks are glslang's, less the default block.
    int defaultBlock = -1;
    std::vector<GLint> glBlockOf(static_cast<size_t>(program.getNumUniformBlocks()), -1);
    for (int i = 0; i < program.getNumUniformBlocks(); ++i) {
        const glslang::TObjectReflection& b = program.getUniformBlock(i);
        // The fragment stage's FragmentPush is not a GL block.
        if (b.getType() && b.getType()->getQualifier().isPushConstant()) continue;
        if (b.name == kDefaultBlockName) {
            defaultBlock = i;
            iface.defaultBlockBinding = b.getBinding();
            iface.defaultBlockSize = (static_cast<uint32_t>(std::max(b.size, 0)) + 15u) & ~15u;
            continue;
        }
        VkUniformBlockInfo info;
        info.name = userName(b.name);
        info.dataSize = static_cast<uint32_t>(std::max(b.size, 0));
        info.descriptorBinding = static_cast<uint32_t>(b.getBinding());
        for (const VkUniformBlockInfo& prior : iface.uniformBlocks)
            if (prior.descriptorBinding == info.descriptorBinding) ++info.arrayElement;
        info.referencedByVertex = (b.stages & EShLangVertexMask) != 0;
        info.referencedByFragment = (b.stages & EShLangFragmentMask) != 0;
        glBlockOf[static_cast<size_t>(i)] = static_cast<GLint>(iface.uniformBlocks.size());
        iface.uniformBlocks.push_back(std::move(info));
    }

    GLint nextLocation = 0;
    auto giveLocations = [&](VkUniformInfo& u) {
        u.location = nextLocation;
        for (GLint e = 0; e < u.size; ++e)
            iface.locations.push_back({static_cast<uint32_t>(iface.uniforms.size()), static_cast<uint32_t>(e)});
        nextLocation += u.size;
    };

    for (int i = 0; i < program.getNumUniformVariables(); ++i) {
        const glslang::TObjectReflection& r = program.getUniform(i);
        VkUniformInfo u;
        u.name = userName(r.name);
        u.type = static_cast<GLenum>(r.glDefineType);
        u.size = std::max(1, r.size);
        const TypeInfo t = typeInfo(u.type);
        u.typeInfo = t;

        if (r.index >= 0 && r.index == defaultBlock) {
            // A default-block uniform is active only where live code reads
            // it: reflection lists every member of the block, and marks the
            // stages of those it found dereferenced.
            if (r.stages == 0) continue;
            u.offset = static_cast<uint32_t>(std::max(r.offset, 0));
            u.arrayStride = u.size > 1 ? std140ArrayStride(u.type) : 0;
            u.matrixStride = t.isMatrix() ? 16 : 0;
            giveLocations(u);
        } else if (r.index >= 0 && static_cast<size_t>(r.index) < glBlockOf.size() &&
                   glBlockOf[static_cast<size_t>(r.index)] >= 0) {
            const GLint block = glBlockOf[static_cast<size_t>(r.index)];
            u.blockIndex = block;
            u.offset = static_cast<uint32_t>(std::max(r.offset, 0));
            u.arrayStride = u.size > 1 ? static_cast<uint32_t>(std::max(r.arrayStride, 0)) : 0;
            u.matrixStride = t.isMatrix() ? 16 : 0;
            const glslang::TType* type = r.getType();
            u.rowMajor = t.isMatrix() && type && type->getQualifier().layoutMatrix == glslang::ElmRowMajor;
            // A member of an array of blocks belongs to every element.
            const uint32_t binding = iface.uniformBlocks[static_cast<size_t>(block)].descriptorBinding;
            for (VkUniformBlockInfo& b : iface.uniformBlocks)
                if (b.descriptorBinding == binding)
                    b.activeUniformIndices.push_back(static_cast<GLuint>(iface.uniforms.size()));
        } else if (t.kind == TypeInfo::Kind::Sampler && r.getBinding() >= 0) {
            VkSamplerBinding s;
            s.binding = static_cast<uint32_t>(r.getBinding());
            s.count = static_cast<uint32_t>(u.size);
            s.type = u.type;
            s.firstUnit = iface.samplerUnitCount;
            iface.samplerUnitCount += s.count;
            // Visible only where it is sampled, so each stage's samplers
            // count against that stage's descriptor limit alone.
            if (r.stages & EShLangVertexMask) {
                s.stages |= VK_SHADER_STAGE_VERTEX_BIT;
                iface.vertexSamplerUnits += s.count;
            }
            if (r.stages & EShLangFragmentMask) {
                s.stages |= VK_SHADER_STAGE_FRAGMENT_BIT;
                iface.fragmentSamplerUnits += s.count;
            }
            u.sampler = static_cast<int32_t>(iface.samplers.size());
            iface.samplers.push_back(s);
            giveLocations(u);
        } else {
            continue;
        }
        iface.uniforms.push_back(std::move(u));
    }
}

// Lay out the transform feedback varyings over the vertex stage's outputs
// (read from its parse tree), with the ES 3.0 link errors.
bool feedbackInterface(glslang::TShader& vs, const FeedbackRequest& request, ProgramInterface& iface,
                       std::string& log) {
    std::unordered_map<std::string, const glslang::TType*> outputs;
    const glslang::TIntermediate* im = vs.getIntermediate();
    TIntermNode* rootNode = im ? im->getTreeRoot() : nullptr;
    glslang::TIntermAggregate* root = rootNode ? rootNode->getAsAggregate() : nullptr;
    for (TIntermNode* node : root ? root->getSequence() : glslang::TIntermSequence{}) {
        glslang::TIntermAggregate* agg = node->getAsAggregate();
        if (!agg || agg->getOp() != glslang::EOpLinkerObjects) continue;
        for (TIntermNode* obj : agg->getSequence()) {
            glslang::TIntermSymbol* sym = obj->getAsSymbolNode();
            if (sym && sym->getQualifier().storage == glslang::EvqVaryingOut)
                outputs[sym->getName().c_str()] = &sym->getType();
        }
    }

    const bool separate = request.bufferMode == GL_SEPARATE_ATTRIBS;
    if (separate && request.varyings.size() > kMaxFeedbackBuffers) {
        log += "ERROR: more separate transform feedback varyings than MAX_TRANSFORM_FEEDBACK_SEPARATE_ATTRIBS\n";
        return false;
    }
    uint32_t words = 0;
    for (size_t i = 0; i < request.varyings.size(); ++i) {
        const std::string& name = request.varyings[i];
        for (size_t j = 0; j < i; ++j) {
            if (request.varyings[j] == name) {
                log += "ERROR: transform feedback varying '" + name + "' is named twice\n";
                return false;
            }
        }
        VkFeedbackVarying v;
        v.name = name;
        if (name == "gl_Position") {
            v.type = GL_FLOAT_VEC4;
        } else if (name == "gl_PointSize") {
            v.type = GL_FLOAT;
        } else {
            FeedbackTarget target;
            if (!resolveFeedbackName(internalName(name), outputs, target)) {
                log += "ERROR: transform feedback varying '" + name + "' is not an output of the vertex shader\n";
                return false;
            }
            v.type = target.type->isStruct() ? 0 : glTypeOf(*target.type);
            if (v.type == 0) {
                log += "ERROR: transform feedback varying '" + name + "' has a type that cannot be captured\n";
                return false;
            }
            v.array = target.type->isArray() && !target.elementOf;
            v.size = v.array ? std::max(1, target.type->getOuterArraySize()) : 1;
        }
        v.components = typeInfo(v.type).components() * static_cast<uint32_t>(v.size);
        if (separate) {
            if (v.components > 4) {
                log += "ERROR: transform feedback varying '" + name +
                       "' has more than MAX_TRANSFORM_FEEDBACK_SEPARATE_COMPONENTS components\n";
                return false;
            }
            v.buffer = static_cast<uint32_t>(i);
            iface.feedbackStrides[i] = v.components;
        } else {
            v.offset = words;
        }
        words += v.components;
        iface.feedbackVaryings.push_back(v);
    }
    if (!separate && words > 64) {
        log += "ERROR: the transform feedback varyings exceed MAX_TRANSFORM_FEEDBACK_INTERLEAVED_COMPONENTS\n";
        return false;
    }
    if (!separate) iface.feedbackStrides[0] = words;
    iface.feedbackBufferMode = request.bufferMode;
    iface.feedbackBuffers = separate ? static_cast<uint32_t>(request.varyings.size()) : 1;
    return true;
}

// The vertex stage's main when it captures: kVertexEpilogue's, storing each
// captured varying's words (as uint bits) at the vertex's record before GL's
// depth is mapped to Vulkan's.
std::string captureEpilogue(const ProgramInterface& iface) {
    std::string out = "\n#undef main\n";
    for (uint32_t b = 0; b < iface.feedbackBuffers; ++b)
        out += "layout(std430, set = 0, binding = " + std::to_string(kFeedbackBinding + b) +
               ") buffer BroFeedback" + std::to_string(b) + " { uint bro_feedback" + std::to_string(b) + "[]; };\n";
    out += "layout(push_constant) uniform BroFeedbackPush {\n"
           "    layout(offset = " + std::to_string(kFeedbackPushOffset) + ") uint base;\n"
           "    uint first;\n    uint count;\n";
    for (uint32_t b = 0; b < kMaxFeedbackBuffers; ++b) out += "    uint wordOffset" + std::to_string(b) + ";\n";
    out += "} bro_feedbackPush;\n"
           "void main() {\n"
           "    gl_PointSize = 1.0;\n"
           "    bro_user_main();\n"
           "    uint bro_v = uint(gl_VertexIndex) - bro_feedbackPush.first;\n"
           "    if (bro_v < bro_feedbackPush.count) {\n"
           "        uint bro_r = bro_feedbackPush.base + uint(gl_InstanceIndex) * bro_feedbackPush.count + bro_v;\n";
    for (const VkFeedbackVarying& v : iface.feedbackVaryings) {
        const TypeInfo t = typeInfo(v.type);
        const std::string buffer = std::to_string(v.buffer);
        const std::string at = "bro_feedbackPush.wordOffset" + buffer + " + bro_r * " +
                               std::to_string(iface.feedbackStrides[v.buffer]) + "u + " + std::to_string(v.offset) +
                               "u";
        const uint32_t per = t.components();
        for (uint32_t k = 0; k < v.components; ++k) {
            std::string expr = internalName(v.name);
            if (v.array) expr += "[" + std::to_string(k / per) + "]";
            const uint32_t within = k % per;
            if (t.isMatrix())
                expr += "[" + std::to_string(within / t.rows) + "][" + std::to_string(within % t.rows) + "]";
            else if (t.rows > 1)
                expr += "[" + std::to_string(within) + "]";
            if (t.kind == TypeInfo::Kind::Float) expr = "floatBitsToUint(" + expr + ")";
            else if (t.kind == TypeInfo::Kind::Int) expr = "uint(" + expr + ")";
            out += "        bro_feedback" + buffer + "[" + at + " + " + std::to_string(k) + "u] = " + expr + ";\n";
        }
    }
    out += "    }\n"
           "    gl_Position.z = (gl_Position.z + gl_Position.w) * 0.5;\n"
           "}\n";
    return out;
}

void reflectOutputs(glslang::TProgram& program, ProgramInterface& iface) {
    for (int i = 0; i < program.getNumPipeOutputs(); ++i) {
        const glslang::TObjectReflection& out = program.getPipeOutput(i);
        if (!(out.stages & EShLangFragmentMask)) continue;
        const std::string name = userName(out.name);
        if (name.rfind("gl_", 0) == 0 || name.rfind("bro_", 0) == 0) continue;
        iface.fragDataLocations[name] = static_cast<GLint>(out.layoutLocation());
    }
}

} // namespace bro::webgl::vk::glsl::detail
