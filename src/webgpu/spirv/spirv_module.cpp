// The module as a whole: its functions, one for each way they are called, and
// its entry points, with what they take from the pipeline and give to it.

#include "webgpu/spirv/spirv_generator.h"

#include <spirv/unified1/GLSL.std.450.h>

#include <algorithm>

namespace bro::webgpu::spirv {

std::vector<uint32_t> generate(wgsl::Module& module, const GenerateOptions& options) { return Generator(module, options).run(); }

std::vector<uint32_t> Generator::run() {
    for (const Expr& e : w_.exprs) {
        if (e.kind != Expr::Kind::Builtin) continue;
        storageBarriers_ = storageBarriers_ || e.fn == Fn::StorageBarrier;
        textureBarriers_ = textureBarriers_ || e.fn == Fn::TextureBarrier;
    }
    for (const EntryPoint& e : w_.entryPoints) {
        Entry& entry = entries_.emplace_back();
        entry.id = m_.new_id();
        entry.point = &e;
        writeEntry(entry);
    }
    for (size_t i = 0; i < instances_.size(); ++i) writeInstance(instances_[i]);
    sizeWorkgroups();
    for (const Entry& e : entries_) closeEntry(e);
    if (entries_.empty()) {
        // SPIR-V has no module without an entry point; this one is in no reflection.
        Code nothing;
        nothing.id = m_.new_id();
        code_ = &nothing;
        start(m_.t_void(), {}, "nothing");
        end(spv::OpReturn);
        finish();
        m_.add_entry_point(spv::ExecutionModelGLCompute, nothing.id, "nothing", {});
        m_.add_execution_mode(nothing.id, spv::ExecutionModeLocalSize, {1, 1, 1});
    }
    return brass::spirv::write(m_);
}

const Facts& Generator::facts(const Func& f) {
    std::unique_ptr<Facts>& known = facts_[&f];
    if (!known) known = std::make_unique<Facts>(f);
    return *known;
}

void Generator::start(Id ret, const std::vector<Id>& params, const std::string& name) {
    fn_ = brass::spirv::Function{};
    fn_.id = code_->id;
    fn_.return_type = ret;
    fn_.fn_type = m_.t_function(ret, params);
    fn_.name = name;
    for (const Id t : params) fn_.params.emplace_back(spv::OpFunctionParameter, t, m_.new_id());
    m_.set_name(fn_.id, name);
    locals_.clear();
    outputs_.clear();
    builtinInputs_.clear();
    values_.clear();
    places_.clear();
    spills_.clear();
    handed_.clear();
    scopes_.clear();
    begin(m_.new_id());
}

void Generator::finish() {
    std::vector<Inst>& first = fn_.blocks.front().insts;
    first.insert(first.begin(), locals_.begin(), locals_.end());
    m_.functions.push_back(std::move(fn_));
}

// --- functions -------------------------------------------------------------------

Generator::Instance& Generator::instance(const Func& f, std::vector<Shape> shapes) {
    std::vector<uint64_t> key;
    const auto add = [&](const void* p) { key.push_back(reinterpret_cast<uintptr_t>(p)); };
    for (const Shape& s : shapes) {
        const Place& p = s.place;
        add(s.handle);
        add(p.root);
        add(p.type);
        if (!p.type) continue;
        add(p.whole);
        add(p.loose);
        key.insert(key.end(), {p.first, p.column ? 1u : 0u, p.component ? 1u : 0u, p.way.size()});
        for (const Step& step : p.way) key.push_back(step.fixed ? step.id : 0);
    }
    Instance*& in = instanceOf_[{&f, std::move(key)}];
    if (!in) {
        in = &instances_.emplace_back();
        in->id = m_.new_id();
        in->func = &f;
        in->shapes = std::move(shapes);
    }
    return *in;
}

void Generator::writeInstance(Instance& in) {
    const Func& f = *in.func;
    code_ = &in;
    entry_ = nullptr;
    known_ = &facts(f);

    // Whatever of a pointer is not known: the variable, if it is a function's,
    // and the indices.
    const auto unknown = [](Place& p, auto&& each) {
        for (Step& s : p.way)
            if (!s.fixed) each(s.id);
        if (p.column) each(p.column);
        if (p.component) each(p.component);
    };
    const Id index = type(w_.types.u32());
    std::vector<Id> params;
    for (size_t i = 0; i < f.params.size(); ++i) {
        Shape& s = in.shapes[i];
        if (s.handle) continue;
        if (!s.place.type) {
            params.push_back(type(f.params[i]->type));
            continue;
        }
        if (!s.place.root) params.push_back(pointerType(s.place.storage, type(s.place.whole)));
        unknown(s.place, [&](Id&) { params.push_back(index); });
    }
    start(type(f.result), params, f.name);

    size_t next = 0;
    for (size_t i = 0; i < f.params.size(); ++i) {
        const Var* v = f.params[i];
        const Shape& s = in.shapes[i];
        if (s.handle) {
            handed_[v] = s.handle;
        } else if (s.place.type) {
            Place p = s.place;
            p.base = p.root ? variable(*p.root).base : fn_.params[next++].result;
            unknown(p, [&](Id& id) { id = fn_.params[next++].result; });
            places_[v] = std::move(p);
        } else {
            const Id id = values_[v] = fn_.params[next++].result;
            m_.set_name(id, v->name);
            if (known_->isIndexed(v)) {
                const Id spill = spills_[v] = local(v->type);
                effect(spv::OpStore, {spill, id});
            }
        }
    }
    block(f.body);
    if (!dead_) {
        if (f.result->kind == TypeKind::Void) end(spv::OpReturn);
        else end(spv::OpReturnValue, zero(f.result));
    }
    finish();
}

// --- entry points ----------------------------------------------------------------

namespace {

spv::BuiltIn builtIn(BuiltinValue b, bool output) {
    switch (b) {
        case BuiltinValue::VertexIndex: return spv::BuiltInVertexIndex;
        case BuiltinValue::InstanceIndex: return spv::BuiltInInstanceIndex;
        case BuiltinValue::ClipDistances: return spv::BuiltInClipDistance;
        case BuiltinValue::Position: return output ? spv::BuiltInPosition : spv::BuiltInFragCoord;
        case BuiltinValue::FrontFacing: return spv::BuiltInFrontFacing;
        case BuiltinValue::FragDepth: return spv::BuiltInFragDepth;
        case BuiltinValue::PrimitiveIndex: return spv::BuiltInPrimitiveId;
        case BuiltinValue::SampleIndex: return spv::BuiltInSampleId;
        case BuiltinValue::SampleMask: return spv::BuiltInSampleMask;
        case BuiltinValue::LocalInvocationId: return spv::BuiltInLocalInvocationId;
        case BuiltinValue::LocalInvocationIndex: return spv::BuiltInLocalInvocationIndex;
        case BuiltinValue::GlobalInvocationId: return spv::BuiltInGlobalInvocationId;
        case BuiltinValue::WorkgroupId: return spv::BuiltInWorkgroupId;
        case BuiltinValue::NumWorkgroups: return spv::BuiltInNumWorkgroups;
        case BuiltinValue::SubgroupInvocationId: return spv::BuiltInSubgroupLocalInvocationId;
        case BuiltinValue::SubgroupSize: return spv::BuiltInSubgroupSize;
        case BuiltinValue::SubgroupId: return spv::BuiltInSubgroupId;
        case BuiltinValue::NumSubgroups: return spv::BuiltInNumSubgroups;
        case BuiltinValue::None: break;
    }
    return spv::BuiltInMax;
}

} // namespace

/// The variable of an input that the pipeline makes.
Id Generator::builtinInput(BuiltinValue b, const Type* t) {
    Id& id = builtinInputs_[b];
    if (id) return id;
    switch (b) {
        case BuiltinValue::PrimitiveIndex: m_.add_capability(spv::CapabilityGeometry); break;
        case BuiltinValue::SampleIndex: m_.add_capability(spv::CapabilitySampleRateShading); break;
        case BuiltinValue::SubgroupInvocationId:
        case BuiltinValue::SubgroupSize:
        case BuiltinValue::SubgroupId:
        case BuiltinValue::NumSubgroups: m_.add_capability(spv::CapabilityGroupNonUniform); break;
        default: break;
    }
    id = global(type(t), spv::StorageClassInput);
    m_.decorate(id, spv::DecorationBuiltIn, {static_cast<uint32_t>(builtIn(b, false))});
    const Type* scalar = t->isArray() ? t->element : t->scalar;
    if (entry_->stage == ShaderStage::Fragment && scalar->isInteger()) m_.decorate(id, spv::DecorationFlat);
    return id;
}

Generator::Slot Generator::slot(const EntryPoint& e, const IoSlot& io, bool output) {
    Slot s;
    s.type = s.as = io.type;
    s.param = io.param;
    s.member = io.member;
    s.builtin = io.io.builtin;
    // A mask is an array, of one word for as many samples as there are.
    if (s.builtin == BuiltinValue::SampleMask) s.as = w_.types.array(io.type, 1);
    if (s.builtin != BuiltinValue::None) {
        if (!output) {
            s.var = builtinInput(s.builtin, s.as);
            return s;
        }
        s.var = global(type(s.as), spv::StorageClassOutput);
        m_.decorate(s.var, spv::DecorationBuiltIn, {static_cast<uint32_t>(builtIn(s.builtin, true))});
        if (s.builtin == BuiltinValue::ClipDistances) m_.add_capability(spv::CapabilityClipDistance);
        if (io.io.invariant) m_.decorate(s.var, spv::DecorationInvariant);
        return s;
    }
    if (io.type->scalar->kind == TypeKind::F16) s.as = w_.types.withScalar(io.type, w_.types.f32());
    s.var = global(type(s.as), output ? spv::StorageClassOutput : spv::StorageClassInput);
    m_.set_name(s.var, io.name);
    m_.decorate(s.var, spv::DecorationLocation, {static_cast<uint32_t>(io.io.location)});
    if (io.io.blendSrc >= 0) m_.decorate(s.var, spv::DecorationIndex, {static_cast<uint32_t>(io.io.blendSrc)});
    if (output || e.stage != ShaderStage::Fragment) return s;
    if (io.io.interpolation == Interpolation::Flat || io.type->scalar->isInteger()) {
        m_.decorate(s.var, spv::DecorationFlat);
        return s;
    }
    if (io.io.interpolation == Interpolation::Linear) m_.decorate(s.var, spv::DecorationNoPerspective);
    if (io.io.sampling == Sampling::Centroid) m_.decorate(s.var, spv::DecorationCentroid);
    if (io.io.sampling == Sampling::Sample) {
        m_.add_capability(spv::CapabilitySampleRateShading);
        m_.decorate(s.var, spv::DecorationSample);
    }
    return s;
}

void Generator::readInputs(const EntryPoint& e) {
    std::vector<std::vector<Id>> members(e.func->params.size());
    for (const IoSlot& io : e.inputs) {
        const Slot s = slot(e, io, false);
        Id v = emit(spv::OpLoad, type(s.as), {s.var});
        if (s.as->isArray()) v = extract(v, s.type, {0});
        else v = convert(v, s.as, s.type);
        const size_t param = static_cast<size_t>(s.param);
        if (s.member < 0) {
            values_[e.func->params[param]] = v;
            continue;
        }
        members[param].resize(e.func->params[param]->type->def->members.size());
        members[param][static_cast<size_t>(s.member)] = v;
    }
    for (size_t i = 0; i < members.size(); ++i) {
        const Var* v = e.func->params[i];
        if (!members[i].empty()) values_[v] = emit(spv::OpCompositeConstruct, type(v->type), members[i]);
    }
}

void Generator::writeOutputs(const Expr* result) {
    if (!result) return;
    const Id value = expr(*result);
    for (const Slot& s : outputs_) {
        Id v = s.member < 0 ? value : extract(value, s.type, {static_cast<uint32_t>(s.member)});
        if (s.builtin == BuiltinValue::SampleMask) v = emit(spv::OpCompositeConstruct, type(s.as), {v});
        else if (s.builtin == BuiltinValue::FragDepth) v = ext(GLSLstd450NClamp, type(s.type), {v, number(s.type, 0), number(s.type, 1)});
        else if (s.as != s.type) v = convert(v, s.type, s.as);
        effect(spv::OpStore, {s.var, v});
    }
}

void Generator::writeEntry(Entry& entry) {
    const EntryPoint& e = *entry.point;
    code_ = &entry;
    entry_ = &e;
    known_ = &facts(*e.func);
    start(m_.t_void(), {}, e.name);
    readInputs(e);
    for (const IoSlot& io : e.outputs) outputs_.push_back(slot(e, io, true));
    if (e.stage == ShaderStage::Vertex) {
        const Id size = global(m_.t_float(32), spv::StorageClassOutput);
        m_.decorate(size, spv::DecorationBuiltIn, {static_cast<uint32_t>(spv::BuiltInPointSize)});
        effect(spv::OpStore, {size, m_.c_f32(1)});
    }
    for (const Var* v : e.privates)
        if (v->init && !v->init->isConst()) store(variable(*v), expr(*v->init));
    clearWorkgroup(e);
    block(e.func->body);
    if (!dead_) end(spv::OpReturn);
    finish();
}

/// `var<workgroup>` starts as zeros: an array by all the invocations together,
/// the rest by the first of them.
void Generator::clearWorkgroup(const EntryPoint& e) {
    if (e.workgroupVars.empty()) return;
    const Type* u32t = w_.types.u32();
    const Id u = type(u32t), yes = m_.t_bool();
    const Id me = emit(spv::OpLoad, u, {builtinInput(BuiltinValue::LocalInvocationIndex, u32t)});
    std::vector<const Var*> arrays, others;
    for (const Var* v : e.workgroupVars) (v->type->isArray() && (v->type->countExpr || v->type->count >= 32) ? arrays : others).push_back(v);
    if (!others.empty()) {
        const Id body = m_.new_id(), merge = m_.new_id();
        const Id first = emit(spv::OpIEqual, yes, {me, u32(0)});
        selection(merge);
        branchIf(first, body, merge);
        begin(body);
        for (const Var* v : others) effect(spv::OpStore, {variable(*v).base, zero(v->type)});
        branch(merge);
        begin(merge);
    }
    if (!arrays.empty()) {
        const auto& size = e.func->workgroupSize;
        const Id all = emit(spv::OpIMul, u, {emit(spv::OpIMul, u, {dimension(*size[0]), dimension(*size[1])}), dimension(*size[2])});
        for (const Var* v : arrays) {
            const Id header = m_.new_id(), body = m_.new_id(), next = m_.new_id(), merge = m_.new_id(), more = m_.new_id();
            const Id from = here();
            branch(header);
            begin(header);
            const Id i = put(Inst(spv::OpPhi, u).id(me).id(from).id(more).id(next));
            const Id inside = emit(spv::OpULessThan, yes, {i, lengthId(v->type)});
            put(Inst(spv::OpLoopMerge).id(merge).id(next).lit(spv::LoopControlMaskNone));
            branchIf(inside, body, merge);
            begin(body);
            Place p = variable(*v);
            enter(p, {i, false}, v->type->element);
            effect(spv::OpStore, {pointer(p), zero(v->type->element)});
            branch(next);
            begin(next);
            fn_.blocks.back().insts.push_back(Inst(spv::OpIAdd, u, more).id(i).id(all));
            branch(header);
            begin(merge);
        }
    }
    barrier(spv::MemorySemanticsWorkgroupMemoryMask);
}

/// One dimension of a workgroup, a u32.
Id Generator::dimension(const Expr& e) {
    if (e.isConst()) return u32(static_cast<uint32_t>(e.value[0].i));
    if (options_.overrides) {
        std::string why;
        if (const std::optional<Value> v = evaluate(e, *options_.overrides, why)) return u32(static_cast<uint32_t>((*v)[0].i));
    }
    Id id = specialize(e);
    if (!id) throw CompileError{e.span, "a workgroup size cannot be worked out from overrides in floating point"};
    const bool was = std::exchange(special_, true);
    id = bits(id, e.type);
    special_ = was;
    return id;
}

/// The constant that is the WorkgroupSize is so for every entry point: where
/// they differ and depend on overrides, each has its own LocalSizeId.
void Generator::sizeWorkgroups() {
    struct Size {
        Id entry = 0;
        std::array<Id, 3> ids = {};
        std::vector<uint32_t> literal;
        bool special = false;
    };
    std::vector<Size> sizes;
    bool special = false, same = true;
    for (const Entry& e : entries_) {
        if (e.point->stage != ShaderStage::Compute) continue;
        Size s;
        s.entry = e.id;
        for (size_t i = 0; i < 3; ++i) {
            const Expr& d = *e.point->func->workgroupSize[i];
            s.ids[i] = dimension(d);
            std::string why;
            std::optional<Value> known = d.isConst() ? std::optional<Value>(d.value) : std::nullopt;
            if (!known && options_.overrides) known = evaluate(d, *options_.overrides, why);
            s.special = s.special || !known;
            s.literal.push_back(known ? static_cast<uint32_t>((*known)[0].i) : 1u);
        }
        special = special || s.special;
        same = same && (sizes.empty() || sizes[0].ids == s.ids);
        sizes.push_back(std::move(s));
    }
    if (special && same) {
        const Id size = m_.spec_composite(m_.t_vector(m_.t_int(32), 3), {sizes[0].ids[0], sizes[0].ids[1], sizes[0].ids[2]});
        m_.decorate(size, spv::DecorationBuiltIn, {static_cast<uint32_t>(spv::BuiltInWorkgroupSize)});
    }
    for (const Size& s : sizes) {
        if (!s.special || same) {
            m_.add_execution_mode(s.entry, spv::ExecutionModeLocalSize, s.literal);
        } else {
            Inst mode(spv::OpExecutionModeId);
            mode.id(s.entry).lit(static_cast<uint32_t>(spv::ExecutionModeLocalSizeId));
            for (const Id d : s.ids) mode.id(d);
            m_.execution_modes.push_back(std::move(mode));
        }
    }
}

void Generator::closeEntry(const Entry& entry) {
    std::set<Id> uses;
    std::set<const Code*> seen = {&entry};
    std::vector<const Code*> open = {&entry};
    while (!open.empty()) {
        const Code* c = open.back();
        open.pop_back();
        uses.insert(c->uses.begin(), c->uses.end());
        for (const Code* callee : c->calls)
            if (seen.insert(callee).second) open.push_back(callee);
    }
    spv::ExecutionModel model = spv::ExecutionModelGLCompute;
    if (entry.point->stage == ShaderStage::Vertex) model = spv::ExecutionModelVertex;
    if (entry.point->stage == ShaderStage::Fragment) {
        model = spv::ExecutionModelFragment;
        m_.add_execution_mode(entry.id, spv::ExecutionModeOriginUpperLeft, {});
        if (entry.point->output(BuiltinValue::FragDepth)) m_.add_execution_mode(entry.id, spv::ExecutionModeDepthReplacing, {});
    }
    m_.add_entry_point(model, entry.id, entry.point->name, std::vector<Id>(uses.begin(), uses.end()));
}

} // namespace bro::webgpu::spirv
