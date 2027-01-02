// Linking a program: the interface the two stages have between them and to the
// context, and their SPIR-V made for it.

#include "webgl/essl/essl_codegen.h"
#include "webgl/vulkan/webgl_vk_glsl.h"

#include <algorithm>
#include <charconv>

namespace bro::webgl::vk::glsl {

namespace {

using essl::Basic;
using essl::Dim;
using essl::Path;
using essl::Shader;
using essl::Storage;
using essl::Type;
using essl::Uses;
using essl::Var;

// Samplers have the bindings from 0, uniform blocks those after them, the
// default block (a uniform buffer of its own) the one after those, and the
// capture buffers the ones from kFeedbackBinding.
constexpr uint32_t kFirstBlockBinding = kMaxTextureUnits;
constexpr uint32_t kDefaultBlockBinding = 104;
static_assert(kFirstBlockBinding + kMaxUniformBufferBindings <= kDefaultBlockBinding && kDefaultBlockBinding < kFeedbackBinding);

struct LinkError {
    std::string message;
};
[[noreturn]] void fail(std::string message) { throw LinkError{std::move(message)}; }

// The GL enum of a type, or of what it is an array of; 0 for a structure.
GLenum glType(const Type& t) {
    static constexpr GLenum kMatrices[3][3] = {
        {GL_FLOAT_MAT2, GL_FLOAT_MAT2x3, GL_FLOAT_MAT2x4},
        {GL_FLOAT_MAT3x2, GL_FLOAT_MAT3, GL_FLOAT_MAT3x4},
        {GL_FLOAT_MAT4x2, GL_FLOAT_MAT4x3, GL_FLOAT_MAT4},
    };
    static constexpr GLenum kVectors[4][4] = {
        {GL_FLOAT, GL_FLOAT_VEC2, GL_FLOAT_VEC3, GL_FLOAT_VEC4},
        {GL_INT, GL_INT_VEC2, GL_INT_VEC3, GL_INT_VEC4},
        {GL_UNSIGNED_INT, GL_UNSIGNED_INT_VEC2, GL_UNSIGNED_INT_VEC3, GL_UNSIGNED_INT_VEC4},
        {GL_BOOL, GL_BOOL_VEC2, GL_BOOL_VEC3, GL_BOOL_VEC4},
    };
    // By Dim: 2D, 3D, cube, 2D array.
    static constexpr GLenum kSamplers[4][4] = {
        {GL_SAMPLER_2D, GL_SAMPLER_3D, GL_SAMPLER_CUBE, GL_SAMPLER_2D_ARRAY},
        {GL_INT_SAMPLER_2D, GL_INT_SAMPLER_3D, GL_INT_SAMPLER_CUBE, GL_INT_SAMPLER_2D_ARRAY},
        {GL_UNSIGNED_INT_SAMPLER_2D, GL_UNSIGNED_INT_SAMPLER_3D, GL_UNSIGNED_INT_SAMPLER_CUBE, GL_UNSIGNED_INT_SAMPLER_2D_ARRAY},
        {GL_SAMPLER_2D_SHADOW, 0, GL_SAMPLER_CUBE_SHADOW, GL_SAMPLER_2D_ARRAY_SHADOW},
    };
    if (t.basic == Basic::Struct || t.basic == Basic::Void) return 0;
    if (t.basic == Basic::Sampler) {
        const int read = t.shadow ? 3 : t.sampled == Basic::Float ? 0 : t.sampled == Basic::Int ? 1 : 2;
        return kSamplers[read][static_cast<int>(t.dim)];
    }
    if (t.cols > 1) return kMatrices[t.cols - 2][t.rows - 2];
    return kVectors[static_cast<int>(t.basic) - static_cast<int>(Basic::Float)][t.rows - 1];
}

GLint count(const Type& t) { return t.isArray() ? t.array : 1; }

// How many locations a varying or an attribute takes: one a column.
uint32_t slots(const Type& t) {
    uint32_t n = t.cols;
    if (t.basic == Basic::Struct) {
        n = 0;
        for (const essl::Field& f : t.def->fields) n += slots(f.type);
    }
    return n * static_cast<uint32_t>(count(t));
}

const Var* find(const Shader& s, Storage storage, const std::string& name) {
    for (const Var* v : s.globals)
        if (v->storage == storage && v->name == name) return v;
    return nullptr;
}

class Linker {
public:
    Linker(const Shader& vs, const Shader& fs, const Limits& limits, ProgramInterface& out)
        : vs_(vs), fs_(fs), vsUses_(essl::usesOf(vs)), fsUses_(essl::usesOf(fs)), limits_(limits), out_(out) {}

    void run(const std::unordered_map<std::string, GLuint>& bound, const FeedbackRequest& feedback, LinkResult& result) {
        if (vs_.dialect != fs_.dialect) fail("the shaders are of different versions of the language");
        attributes(bound);
        varyings();
        outputs();
        defaultUniforms();
        blocks();
        vsPlan_.defaultBinding = kDefaultBlockBinding;
        fsPlan_.uniforms = vsPlan_.uniforms;
        fsPlan_.samplers = vsPlan_.samplers;
        fsPlan_.blocks = vsPlan_.blocks;
        fsPlan_.defaultBinding = kDefaultBlockBinding;
        if (!feedback.varyings.empty()) capture(feedback);
        result.vertSpirv = essl::generate(vs_, vsUses_, vsPlan_);
        result.fragSpirv = essl::generate(fs_, fsUses_, fsPlan_);
    }

private:
    void attributes(const std::unordered_map<std::string, GLuint>& bound);
    void varyings();
    void outputs();
    void defaultUniforms();
    void blocks();
    void capture(const FeedbackRequest& request);
    void leaves(const Var* inVertex, const Var* inFragment, const Type& t, const std::string& name, Path& path, uint32_t offset);
    void blockLeaves(const Type& t, const std::string& name, uint32_t offset, bool rowMajor, GLint block, std::vector<GLuint>& indices);
    void locate(VkUniformInfo& u);

    const Shader& vs_;
    const Shader& fs_;
    const Uses vsUses_;
    const Uses fsUses_;
    const Limits& limits_;
    ProgramInterface& out_;
    essl::Plan vsPlan_;
    essl::Plan fsPlan_;
};

// Source locations first, then bindAttribLocation, then the lowest free ones,
// in the order they are declared: code that never asks relies on attribute 0
// being the first of them.
void Linker::attributes(const std::unordered_map<std::string, GLuint>& bound) {
    std::vector<const Var*> attribs;
    for (const Var* v : vs_.globals)
        if (v->storage == Storage::In && vsUses_.any(v)) attribs.push_back(v);
    const auto most = static_cast<uint32_t>(limits_.maxVertexAttribs);
    std::vector<const Var*> owner(most, nullptr);
    std::unordered_map<std::string, uint32_t>& at = vsPlan_.inputs;
    const auto claim = [&](const Var* v, uint32_t loc) {
        const uint32_t n = slots(v->type);
        if (n > most || loc > most - n) fail("attribute '" + v->name + "' does not fit below MAX_VERTEX_ATTRIBS");
        for (uint32_t s = loc; s < loc + n; ++s) {
            if (owner[s]) fail("attributes '" + owner[s]->name + "' and '" + v->name + "' alias location " + std::to_string(s));
            owner[s] = v;
        }
        at[v->name] = loc;
    };
    for (const Var* v : attribs)
        if (v->location >= 0) claim(v, static_cast<uint32_t>(v->location));
    for (const Var* v : attribs)
        if (const auto it = bound.find(v->name); it != bound.end() && !at.count(v->name)) claim(v, it->second);
    for (const Var* v : attribs) {
        if (at.count(v->name)) continue;
        const uint32_t n = slots(v->type);
        uint32_t loc = 0;
        for (uint32_t run = 0; run < n && loc + run < most;) {
            if (owner[loc + run]) { loc += run + 1; run = 0; }
            else ++run;
        }
        claim(v, loc);
    }
    for (const Var* v : attribs) {
        const uint32_t loc = at[v->name];
        out_.attribs.push_back({v->name, glType(v->type), count(v->type), static_cast<GLint>(loc)});
        const auto kind = v->type.basic == Basic::Int ? VkVertexInput::Kind::Int : v->type.basic == Basic::Uint ? VkVertexInput::Kind::Uint : VkVertexInput::Kind::Float;
        for (uint32_t s = 0; s < slots(v->type); ++s) out_.vertexInputs.push_back({loc + s, kind});
    }
    std::sort(out_.vertexInputs.begin(), out_.vertexInputs.end(), [](const VkVertexInput& a, const VkVertexInput& b) { return a.location < b.location; });
}

// A varying goes between the stages if the fragment stage reads it.
void Linker::varyings() {
    uint32_t next = 0;
    const bool es100 = fs_.dialect == essl::Dialect::Es100;
    for (const Var* in : fs_.globals) {
        if (in->storage != Storage::In || !fsUses_.any(in)) continue;
        const Var* from = find(vs_, Storage::Out, in->name);
        if (!from) fail("varying '" + in->name + "' is read in the fragment shader and not declared in the vertex shader");
        if (es100 && from->invariant != in->invariant) fail("varying '" + in->name + "' is invariant in one shader and not in the other");
        if (!essl::sameType(from->type, in->type))
            fail("varying '" + in->name + "' is " + essl::typeName(from->type) + " in the vertex shader and " + essl::typeName(in->type) + " in the fragment shader");
        if (from->flat != in->flat) fail("varying '" + in->name + "' is flat in one shader and not in the other");
        vsPlan_.outputs[in->name] = next;
        fsPlan_.inputs[in->name] = next;
        next += slots(in->type);
    }
    // What the fragment stage has of the vertex stage's own outputs is as
    // invariant as they are.
    using enum essl::BuiltInVar;
    const auto invariant = [](const Shader& s, essl::BuiltInVar which) {
        return std::any_of(s.vars.begin(), s.vars.end(), [&](const Var& v) { return v.builtin == which && v.invariant; });
    };
    if (invariant(fs_, FragCoord) && !invariant(vs_, Position)) fail("gl_FragCoord is invariant and gl_Position is not");
    if (invariant(fs_, PointCoord) && !invariant(vs_, PointSize)) fail("gl_PointCoord is invariant and gl_PointSize is not");
    if (next > static_cast<uint32_t>(limits_.maxVaryingVectors))
        fail("the varyings take " + std::to_string(next) + " vectors; MAX_VARYING_VECTORS is " + std::to_string(limits_.maxVaryingVectors));
}

void Linker::outputs() {
    const auto most = static_cast<uint32_t>(limits_.maxDrawBuffers);
    std::vector<const Var*> owner(most, nullptr);
    std::vector<const Var*> unplaced;
    const auto claim = [&](const Var* v, uint32_t loc) {
        const uint32_t n = slots(v->type);
        if (n > most || loc > most - n) fail("output '" + v->name + "' does not fit below MAX_DRAW_BUFFERS");
        for (uint32_t s = loc; s < loc + n; ++s) {
            if (owner[s]) fail("outputs '" + owner[s]->name + "' and '" + v->name + "' share location " + std::to_string(s));
            owner[s] = v;
        }
        out_.fragOutputs |= ((1u << n) - 1) << loc;
        fsPlan_.outputs[v->name] = loc;
        out_.fragDataLocations[v->name] = static_cast<GLint>(loc);
    };
    for (const Var& v : fs_.vars) {
        if (v.storage != Storage::BuiltIn) break;  // they are the first
        if (v.builtin == essl::BuiltInVar::FragColor && fsUses_.any(&v)) out_.fragOutputs |= (1u << fs_.fragColorOutputs) - 1;
        if (v.builtin == essl::BuiltInVar::FragData)
            for (int k = 0; k < v.type.array; ++k)
                if (fsUses_.part(&v, {k})) out_.fragOutputs |= 1u << k;
    }
    for (const Var* v : fs_.globals) {
        if (v->storage != Storage::Out) continue;
        if (v->location >= 0) claim(v, static_cast<uint32_t>(v->location));
        else unplaced.push_back(v);
    }
    for (const Var* v : unplaced) {
        uint32_t loc = 0;
        while (loc < most && owner[loc]) ++loc;
        claim(v, loc);
    }
}

void Linker::locate(VkUniformInfo& u) {
    u.location = static_cast<GLint>(out_.locations.size());
    for (GLint e = 0; e < u.size; ++e) out_.locations.push_back({static_cast<uint32_t>(out_.uniforms.size()), static_cast<uint32_t>(e)});
}

// The active uniforms a default-block uniform is: each of its values and
// samplers that one of the stages reads.
void Linker::leaves(const Var* inVertex, const Var* inFragment, const Type& t, const std::string& name, Path& path, uint32_t offset) {
    const bool byVertex = inVertex && vsUses_.part(inVertex, path), byFragment = inFragment && fsUses_.part(inFragment, path);
    if (!byVertex && !byFragment) return;
    if (t.basic == Basic::Struct) {
        const auto fields = [&](const std::string& prefix, uint64_t at) {
            for (size_t k = 0; k < t.def->fields.size(); ++k) {
                const essl::Field& f = t.def->fields[k];
                const essl::Layout l = essl::std140(f.type, false);
                if (!essl::isOpaque(f.type)) {
                    if (l.overflow) { fail("default uniform block exceeds maximum size"); return; }
                    at = (at + l.align - 1) / l.align * l.align;
                    if (at > UINT32_MAX) { fail("default uniform block exceeds maximum size"); return; }
                }
                path.push_back(static_cast<int>(k));
                leaves(inVertex, inFragment, f.type, prefix + "." + f.name, path, static_cast<uint32_t>(at));
                path.pop_back();
                if (!essl::isOpaque(f.type)) {
                    at += l.size;
                    if (at > UINT32_MAX) { fail("default uniform block exceeds maximum size"); return; }
                }
            }
        };
        if (!t.isArray()) return fields(name, offset);
        const essl::Layout al = essl::std140(t, false);
        if (al.overflow) { fail("default uniform block exceeds maximum size"); return; }
        for (int e = 0; e < t.array; ++e) {
            const uint64_t elemOff = uint64_t{offset} + uint64_t{al.stride} * static_cast<uint64_t>(e);
            if (elemOff > UINT32_MAX) { fail("default uniform block exceeds maximum size"); return; }
            path.push_back(e);
            fields(name + "[" + std::to_string(e) + "]", elemOff);
            path.pop_back();
        }
        return;
    }
    VkUniformInfo u;
    u.name = t.isArray() ? name + "[0]" : name;
    u.type = glType(t);
    u.typeInfo = typeInfo(u.type);
    u.size = count(t);
    if (t.basic == Basic::Sampler) {
        VkSamplerBinding s;
        s.binding = static_cast<uint32_t>(out_.samplers.size());
        s.count = static_cast<uint32_t>(u.size);
        s.type = u.type;
        s.firstUnit = out_.samplerUnitCount;
        out_.samplerUnitCount += s.count;
        // Only the stages that sample it see it, so each one's count against
        // its own limit.
        if (byVertex) {
            s.stages |= VK_SHADER_STAGE_VERTEX_BIT;
            out_.vertexSamplerUnits += s.count;
        }
        if (byFragment) {
            s.stages |= VK_SHADER_STAGE_FRAGMENT_BIT;
            out_.fragmentSamplerUnits += s.count;
        }
        u.sampler = static_cast<int32_t>(out_.samplers.size());
        vsPlan_.samplers[name] = s.binding;
        out_.samplers.push_back(s);
    } else {
        u.offset = offset;
        u.arrayStride = t.isArray() ? essl::std140(t, false).stride : 0;
        u.matrixStride = t.cols > 1 ? 16 : 0;
    }
    locate(u);
    out_.uniforms.push_back(std::move(u));
}

void Linker::defaultUniforms() {
    uint64_t end = 0;
    const auto add = [&](const Var* v, const Var* f) {
        const Type& t = v ? v->type : f->type;
        const std::string& name = v ? v->name : f->name;
        if (v && f && !essl::sameType(v->type, f->type))
            fail("uniform '" + name + "' is " + essl::typeName(v->type) + " in the vertex shader and " + essl::typeName(f->type) + " in the fragment shader");
        uint64_t offset = 0;
        if (!essl::isOpaque(t)) {
            const essl::Layout l = essl::std140(t, false);
            if (l.overflow) {
                fail("default uniform block exceeds maximum size");
                return;
            }
            offset = (end + l.align - 1) / l.align * l.align;
            end = offset + l.size;
            if (end > UINT32_MAX || ((end + 15ull) & ~15ull) > UINT32_MAX) {
                fail("default uniform block exceeds maximum size");
                return;
            }
            vsPlan_.uniforms.push_back({name, t, static_cast<uint32_t>(offset)});
        }
        Path path;
        leaves(v, f, t, name, path, static_cast<uint32_t>(offset));
    };
    const auto used = [](const Shader& s, const Uses& uses, const std::string& name) {
        const Var* v = find(s, Storage::Uniform, name);
        return v && uses.any(v) ? v : nullptr;
    };
    for (const Var* v : vs_.globals)
        if (v->storage == Storage::Uniform && vsUses_.any(v)) add(v, used(fs_, fsUses_, v->name));
    for (const Var* f : fs_.globals)
        if (f->storage == Storage::Uniform && fsUses_.any(f) && !used(vs_, vsUses_, f->name)) add(nullptr, f);
    if (end) {
        const uint64_t rounded = (end + 15ull) & ~15ull;
        if (rounded > UINT32_MAX) {
            fail("default uniform block exceeds maximum size");
            return;
        }
        out_.defaultBlockBinding = static_cast<int32_t>(kDefaultBlockBinding);
        out_.defaultBlockSize = static_cast<uint32_t>(rounded);
    }
}

void Linker::blockLeaves(const Type& t, const std::string& name, uint32_t offset, bool rowMajor, GLint block, std::vector<GLuint>& indices) {
    if (t.basic == Basic::Struct) {
        const auto fields = [&](const std::string& prefix, uint64_t at) {
            for (const essl::Field& f : t.def->fields) {
                const bool rows = f.rowMajor >= 0 ? f.rowMajor != 0 : rowMajor;
                const essl::Layout l = essl::std140(f.type, rows);
                if (l.overflow) { fail("uniform block exceeds maximum size"); return; }
                at = (at + l.align - 1) / l.align * l.align;
                if (at > UINT32_MAX) { fail("uniform block exceeds maximum size"); return; }
                blockLeaves(f.type, prefix.empty() ? f.name : prefix + "." + f.name, static_cast<uint32_t>(at), rows, block, indices);
                at += l.size;
                if (at > UINT32_MAX) { fail("uniform block exceeds maximum size"); return; }
            }
        };
        if (!t.isArray()) return fields(name, offset);
        const essl::Layout al = essl::std140(t, rowMajor);
        if (al.overflow) { fail("uniform block exceeds maximum size"); return; }
        for (int e = 0; e < t.array; ++e) {
            const uint64_t elemOff = uint64_t{offset} + uint64_t{al.stride} * static_cast<uint64_t>(e);
            if (elemOff > UINT32_MAX) { fail("uniform block exceeds maximum size"); return; }
            fields(name + "[" + std::to_string(e) + "]", elemOff);
        }
        return;
    }
    VkUniformInfo u;
    u.name = t.isArray() ? name + "[0]" : name;
    u.type = glType(t);
    u.typeInfo = typeInfo(u.type);
    u.size = count(t);
    u.blockIndex = block;
    u.offset = offset;
    u.arrayStride = t.isArray() ? essl::std140(t, rowMajor).stride : 0;
    u.matrixStride = t.cols > 1 ? 16 : 0;
    u.rowMajor = t.cols > 1 && rowMajor;
    indices.push_back(static_cast<GLuint>(out_.uniforms.size()));
    out_.uniforms.push_back(std::move(u));
}

// A block is active, with all its members, if a stage reads any of it.
void Linker::blocks() {
    const auto used = [](const Shader& s, const Uses& uses, const essl::BlockDef& b) {
        return std::any_of(s.globals.begin(), s.globals.end(), [&](const Var* v) { return v->block == &b && uses.any(v); });
    };
    uint32_t binding = kFirstBlockBinding;
    const auto add = [&](const essl::BlockDef& b, bool byVertex, bool byFragment) {
        Type body;
        body.basic = Basic::Struct;
        body.def = &b.body;
        const auto index = static_cast<GLint>(out_.uniformBlocks.size());
        VkUniformBlockInfo info;
        blockLeaves(body, b.instance.empty() ? "" : b.name, 0, b.rowMajor, index, info.activeUniformIndices);
        const essl::Layout bl = essl::std140(body, b.rowMajor);
        if (bl.overflow) {
            fail("uniform block '" + b.name + "' exceeds maximum size");
            return;
        }
        info.dataSize = bl.size;
        info.referencedByVertex = byVertex;
        info.referencedByFragment = byFragment;
        info.descriptorBinding = binding++;
        vsPlan_.blocks[b.name] = info.descriptorBinding;
        for (int e = 0; e < std::max(1, b.count); ++e) {
            info.name = b.count ? b.name + "[" + std::to_string(e) + "]" : b.name;
            info.arrayElement = static_cast<uint32_t>(e);
            out_.uniformBlocks.push_back(info);
        }
    };
    const auto of = [](const Shader& s, const std::string& name) -> const essl::BlockDef* {
        for (const essl::BlockDef* b : s.blocks)
            if (b->name == name) return b;
        return nullptr;
    };
    for (const essl::BlockDef* b : vs_.blocks) {
        const essl::BlockDef* f = of(fs_, b->name);
        if (f) {
            Type x, y;
            x.basic = y.basic = Basic::Struct;
            x.def = &b->body;
            y.def = &f->body;
            if (b->rowMajor != f->rowMajor || b->count != f->count || b->instance.empty() != f->instance.empty() || !essl::sameType(x, y))
                fail("uniform block '" + b->name + "' differs between the shaders");
        }
        const bool byVertex = used(vs_, vsUses_, *b), byFragment = f && used(fs_, fsUses_, *f);
        if (byVertex || byFragment) add(*b, byVertex, byFragment);
    }
    for (const essl::BlockDef* f : fs_.blocks)
        if (!of(vs_, f->name) && used(fs_, fsUses_, *f)) add(*f, false, true);
}

// What a transform feedback name designates: a vertex output, a member of one
// (`s.member`), or an element of an array (`a[2]`, `s.list[1].x`).
bool resolve(const Shader& vs, const std::string& name, const Var*& var, Path& path, Type& type) {
    size_t i = std::min(name.find_first_of(".["), name.size());
    const std::string root = name.substr(0, i);
    var = find(vs, Storage::Out, root);
    for (const Var& v : vs.vars)
        if (v.storage == Storage::BuiltIn && !v.readOnly && v.name == root) var = &v;
    if (!var) return false;
    type = var->type;
    while (i < name.size()) {
        const size_t end = std::min(name.find_first_of(name[i] == '[' ? "]" : ".[", i + 1), name.size());
        const std::string step = name.substr(i + 1, end - i - 1);
        if (name[i] == '[') {
            int index = -1;
            const auto [last, ec] = std::from_chars(step.data(), step.data() + step.size(), index);
            if (end == name.size() || ec != std::errc{} || last != step.data() + step.size() || !type.isArray() || index < 0 || index >= type.array) return false;
            path.push_back(index);
            type = type.element();
            i = end + 1;
            if (i < name.size() && name[i] != '.' && name[i] != '[') return false;
        } else {
            if (!type.isStruct()) return false;
            const auto& fields = type.def->fields;
            const auto f = std::find_if(fields.begin(), fields.end(), [&](const essl::Field& x) { return x.name == step; });
            if (f == fields.end()) return false;
            path.push_back(static_cast<int>(f - fields.begin()));
            type = f->type;
            i = end;
        }
    }
    return true;
}

// Lay out the varyings transform feedback captures, with the errors ES 3.0 has.
void Linker::capture(const FeedbackRequest& request) {
    const bool separate = request.bufferMode == GL_SEPARATE_ATTRIBS;
    if (separate && request.varyings.size() > kMaxFeedbackBuffers)
        fail("more separate transform feedback varyings than MAX_TRANSFORM_FEEDBACK_SEPARATE_ATTRIBS");
    uint32_t words = 0;
    for (size_t i = 0; i < request.varyings.size(); ++i) {
        const std::string& name = request.varyings[i];
        const std::string what = "transform feedback varying '" + name + "' ";
        if (std::count(request.varyings.begin(), request.varyings.begin() + static_cast<std::ptrdiff_t>(i), name)) fail(what + "is named twice");
        essl::Capture c;
        if (!resolve(vs_, name, c.var, c.path, c.type)) fail(what + "is not an output of the vertex shader");
        VkFeedbackVarying v;
        v.name = name;
        v.type = glType(c.type);
        if (!v.type || c.type.basic == Basic::Bool) fail(what + "has a type that cannot be captured");
        v.array = c.type.isArray();
        v.size = count(c.type);
        v.components = typeInfo(v.type).components() * static_cast<uint32_t>(v.size);
        if (separate) {
            if (v.components > 4) fail(what + "has more than MAX_TRANSFORM_FEEDBACK_SEPARATE_COMPONENTS components");
            v.buffer = static_cast<uint32_t>(i);
            out_.feedbackStrides[i] = v.components;
        } else {
            v.offset = words;
        }
        words += v.components;
        c.buffer = v.buffer;
        c.offset = v.offset;
        vsPlan_.captures.push_back(std::move(c));
        out_.feedbackVaryings.push_back(std::move(v));
    }
    if (!separate && words > 64) fail("the transform feedback varyings exceed MAX_TRANSFORM_FEEDBACK_INTERLEAVED_COMPONENTS");
    if (!separate) out_.feedbackStrides[0] = words;
    out_.feedbackBufferMode = request.bufferMode;
    out_.feedbackBuffers = separate ? static_cast<uint32_t>(request.varyings.size()) : 1;
    vsPlan_.captureStrides.assign(out_.feedbackStrides.begin(), out_.feedbackStrides.begin() + out_.feedbackBuffers);
    vsPlan_.captureBinding = kFeedbackBinding;
    vsPlan_.capturePushOffset = kFeedbackPushOffset;
}

} // namespace

LinkResult link(const Shader& vertex, const Shader& fragment, const std::unordered_map<std::string, GLuint>& boundAttribs,
                const Limits& limits, const FeedbackRequest& feedback) {
    LinkResult result;
    try {
        Linker(vertex, fragment, limits, result.iface).run(boundAttribs, feedback, result);
        result.ok = true;
    } catch (const LinkError& e) {
        result.log = "ERROR: " + e.message + "\n";
    } catch (const essl::CompileError& e) {
        result.log = "ERROR: 0:" + std::to_string(e.line) + ": '" + e.token + "' : " + e.message + "\n";
    }
    return result;
}

} // namespace bro::webgl::vk::glsl
