// Variables, the way into them, and reading and writing what is there. An index
// that is not known to be in range is brought into it.

#include "webgpu/spirv/spirv_generator.h"

#include <spirv/unified1/GLSL.std.450.h>

namespace bro::webgpu::spirv {

// --- the module's variables ------------------------------------------------------

Id Generator::bound(Id var, uint32_t group, uint32_t binding, const std::string& name) {
    m_.set_name(var, name);
    m_.decorate(var, spv::DecorationDescriptorSet, {group});
    m_.decorate(var, spv::DecorationBinding, {binding});
    return var;
}

Generator::Place Generator::variable(const Var& v) {
    if (const auto it = globals_.find(&v); it != globals_.end()) {
        use(it->second.base);
        return it->second;
    }
    Place p;
    p.root = &v;
    p.type = p.whole = v.type;
    switch (v.space) {
        case AddressSpace::Uniform:
        case AddressSpace::Storage: {
            const bool stored = v.space == AddressSpace::Storage;
            p.form = stored ? Form::Storage : Form::Uniform;
            p.storage = stored ? spv::StorageClassStorageBuffer : spv::StorageClassUniform;
            p.base = bound(global(blockType(v.type, p.form), p.storage), static_cast<uint32_t>(v.group), static_cast<uint32_t>(v.binding), v.name);
            if (stored && v.access == Access::Read) m_.decorate(p.base, spv::DecorationNonWritable);
            else if (stored && storageBarriers_) m_.decorate(p.base, spv::DecorationCoherent);
            // Anything but a structure is the one member of its block.
            if (isLoose(v.type, p.form)) p.loose = v.type;
            else if (!v.type->isStruct()) p.way.push_back({u32(0), true});
            break;
        }
        case AddressSpace::Workgroup:
            p.storage = spv::StorageClassWorkgroup;
            p.base = global(type(v.type), p.storage);
            m_.set_name(p.base, v.name);
            break;
        default:
            p.storage = spv::StorageClassPrivate;
            p.base = global(type(v.type), p.storage, v.init && v.init->isConst() ? constant(v.type, v.init->value) : zero(v.type));
            m_.set_name(p.base, v.name);
            break;
    }
    globals_[&v] = p;
    use(p.base);
    return p;
}

Id Generator::handleVariable(const Var& v) {
    Id& id = handles_[&v];
    if (!id) {
        const Type* t = v.type;
        id = bound(global(type(t), spv::StorageClassUniformConstant), static_cast<uint32_t>(v.group), static_cast<uint32_t>(v.binding), v.name);
        if (t->isTexture() && t->texture == TextureKind::Storage) {
            if (t->access == Access::Read) m_.decorate(id, spv::DecorationNonWritable);
            if (t->access == Access::Write) m_.decorate(id, spv::DecorationNonReadable);
            if (t->access == Access::ReadWrite && textureBarriers_) m_.decorate(id, spv::DecorationCoherent);
        }
    }
    use(id);
    return id;
}

/// ExternalTextureParams, and the second plane.
const Generator::External& Generator::external(const Var& v) {
    External& x = externals_[&v];
    if (!x.plane0) {
        if (!paramsType_) {
            const Type* row = vec(w_.types.f32(), 4);
            paramsDef_.name = "ExternalTextureParams";
            const auto add = [&](const char* name, const Type* t) {
                StructMember m;
                m.name = name;
                m.type = t;
                paramsDef_.members.push_back(std::move(m));
            };
            add("toRgb", w_.types.array(row, 3));
            add("coords", w_.types.array(row, 2));
            add("size", vec(w_.types.u32(), 2));
            add("planes", w_.types.u32());
            TypeTable::layOut(paramsDef_);
            paramsType_ = w_.types.structure(&paramsDef_);
        }
        const uint32_t group = static_cast<uint32_t>(v.group);
        const ExternalBindings at = externalBindings(static_cast<uint32_t>(v.binding));
        x.plane0 = handleVariable(v);
        x.plane1 = bound(global(type(v.type), spv::StorageClassUniformConstant), group, at.plane1, v.name + "_plane1");
        x.params.form = Form::Uniform;
        x.params.storage = spv::StorageClassUniform;
        x.params.type = x.params.whole = paramsType_;
        x.params.base = bound(global(blockType(paramsType_, Form::Uniform), spv::StorageClassUniform), group, at.params, v.name + "_params");
    }
    use(x.plane0);
    use(x.plane1);
    use(x.params.base);
    return x;
}

// --- places ----------------------------------------------------------------------

Generator::Place Generator::whole(Id variable, spv::StorageClass storage, const Type* t) const {
    Place p;
    p.base = variable;
    p.storage = storage;
    p.type = p.whole = t;
    return p;
}

Generator::Place Generator::table(const Expr& c) {
    const Id value = constant(c.type, c.value);
    Id& var = tables_[value];
    if (!var) var = global(type(c.type), spv::StorageClassPrivate, value);
    use(var);
    return whole(var, spv::StorageClassPrivate, c.type);
}

Generator::Place Generator::place(const Expr& e) {
    switch (e.kind) {
        case Expr::Kind::AddressOf:
        case Expr::Kind::Deref: return place(*e.args[0]);
        case Expr::Kind::Member: {
            Place p = place(*e.args[0]);
            member(p, e.member);
            return p;
        }
        case Expr::Kind::Index: {
            Place p = place(*e.args[0]);
            element(p, *e.args[1]);
            return p;
        }
        default: break;
    }
    if (const auto it = places_.find(e.var); it != places_.end()) return it->second;
    if (known_->isTable(e.var)) return table(*e.var->init);
    return variable(*e.var);
}

void Generator::enter(Place& p, Step at, const Type* t) {
    p.way.push_back(at);
    p.type = t;
    if (isLoose(t, p.form)) {
        p.loose = t;
        p.first = 0;
    }
}

void Generator::member(Place& p, int which) {
    const StructDef& def = *p.type->def;
    const Type* t = def.members[static_cast<size_t>(which)].type;
    const uint32_t at = memberIndex(def, which, p.form);
    if (isLoose(t, p.form)) {
        p.type = p.loose = t;
        p.first = at;
    } else {
        enter(p, {u32(at), true}, t);
    }
}

void Generator::element(Place& p, const Expr& index) {
    const Step at = bounded(index, p);
    const Type* t = p.type->element;
    if (!p.loose) {
        enter(p, at, t);
    } else if (p.column) {
        p.component = at.id;
        p.type = t;
    } else if (at.fixed) {
        p.way.push_back({u32(p.first + static_cast<uint32_t>(index.value[0].i)), true});
        p.type = t;
        p.loose = nullptr;
    } else {
        p.column = at.id;
        p.type = t;
    }
}

Generator::Step Generator::bounded(const Expr& index, const Place& p) {
    const Type* of = p.type;
    const Type* it = index.type;
    uint32_t n = of->isMatrix() ? of->cols : of->isVector() ? of->rows : of->count;
    if (of->isArray() && !n) {
        Id length = 0;
        if (of->countExpr) {
            length = lengthId(of);
        } else {
            // A binding has at least one element.
            if (index.isConst() && !index.value[0].i) return {u32(0), true};
            if (!options_.boundRuntimeArrays) return index.isConst() ? Step{u32(static_cast<uint32_t>(index.value[0].i)), true} : Step{bits(expr(index), it), false};
        }
        const Id at = bits(expr(index), it);
        if (!length) length = arrayLength(p);
        const Id u = type(w_.types.u32());
        return {ext(GLSLstd450UMin, u, {at, emit(spv::OpISub, u, {length, u32(1)})}), false};
    }
    if (index.isConst()) return {u32(static_cast<uint32_t>(index.value[0].i)), true};
    const Id at = bits(expr(index), it);
    if (const auto most = known_->most(index); most && *most < n) return {at, false};
    return {ext(GLSLstd450UMin, type(w_.types.u32()), {at, u32(n - 1)}), false};
}

/// Of a runtime-sized array, which is the last thing in its buffer.
Id Generator::arrayLength(const Place& p) {
    const uint32_t member = p.whole->isStruct() ? static_cast<uint32_t>(p.whole->def->members.size() - 1) : 0;
    return put(Inst(spv::OpArrayLength, type(w_.types.u32())).id(p.base).lit(member));
}

Id Generator::pointer(const Place& p) {
    if (p.way.empty()) return p.base;
    Inst chain(spv::OpAccessChain, pointerType(p.storage, type(p.type, p.form)));
    chain.id(p.base);
    for (const Step& s : p.way) chain.id(s.id);
    return put(std::move(chain));
}

// --- reading and writing ---------------------------------------------------------

Id Generator::load(const Place& p) {
    const Type* t = p.type;
    if (p.loose) {
        std::vector<Id> columns;
        for (uint32_t c = 0; c < p.loose->cols; ++c) {
            Place q = p;
            q.loose = nullptr;
            q.way.push_back({u32(p.first + c), true});
            q.type = p.loose->element;
            columns.push_back(load(q));
        }
        if (!p.column) return emit(spv::OpCompositeConstruct, type(t), columns);
        const Id column = type(p.loose->element);
        Id v = columns[0];
        for (uint32_t c = 1; c < p.loose->cols; ++c)
            v = emit(spv::OpSelect, column, {emit(spv::OpIEqual, m_.t_bool(), {p.column, u32(c)}), columns[c], v});
        return p.component ? emit(spv::OpVectorExtractDynamic, type(t), {v, p.component}) : v;
    }
    if (holdsLoose(t, p.form)) {
        std::vector<Id> parts;
        const uint32_t n = t->isArray() ? t->count : static_cast<uint32_t>(t->def->members.size());
        for (uint32_t i = 0; i < n; ++i) {
            Place q = p;
            if (t->isArray()) enter(q, {u32(i), true}, t->element);
            else member(q, static_cast<int>(i));
            parts.push_back(load(q));
        }
        return emit(spv::OpCompositeConstruct, type(t), parts);
    }
    const Id laid = type(t, p.form), plain = type(t);
    const Id v = emit(spv::OpLoad, laid, {pointer(p)});
    return laid == plain ? v : emit(spv::OpCopyLogical, plain, {v});
}

void Generator::store(const Place& p, Id value) {
    const Id laid = type(p.type, p.form);
    if (laid != type(p.type)) value = emit(spv::OpCopyLogical, laid, {value});
    effect(spv::OpStore, {pointer(p), value});
}

} // namespace bro::webgpu::spirv
