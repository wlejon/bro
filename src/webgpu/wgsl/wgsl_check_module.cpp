// A module's directives and declarations, each checked when it is first named.

#include "webgpu/wgsl/wgsl_builtins.h"
#include "webgpu/wgsl/wgsl_checker.h"

#include <algorithm>
#include <bit>

namespace bro::webgpu::wgsl {

namespace {
constexpr int kMaxDepth = 400;  // of the checker in itself
std::string quoted(std::string_view s) { return "'" + std::string(s) + "'"; }
} // namespace

Checker::Deeper::Deeper(Checker& checker, Span span) : c(checker) {
    if (++c.depth_ > kMaxDepth) {
        --c.depth_;
        fail(span, "the module is nested too deeply");
    }
}

Checker::Checker(Syntax& in, const Options& options, Module& out, std::vector<Message>& messages)
    : in_(in), options_(options), out_(out), messages_(messages), types_(out.types) {}

void Checker::report(const CompileError& e) {
    failed_ = true;
    if (!e.text.empty()) messages_.push_back(out_.locate(e.span, Severity::Error, e.text));
}

void Checker::warn(Span span, std::string text) { messages_.push_back(out_.locate(span, Severity::Warning, std::move(text))); }

bool Checker::run() {
    const auto attempt = [&](auto f) {
        try {
            f();
        } catch (const CompileError& e) {
            report(e);
        }
    };
    attempt([&] { directives(); });
    collect();
    for (Decl* d : in_.decls) {
        attempt([&] { resolve(*d, d->span); });
        if (d->state != Decl::State::Done) continue;
        if (d->kind == Decl::Kind::Struct) out_.structs.push_back(d->resolved->def);
        if (d->kind == Decl::Kind::Var) out_.globals.push_back(d->var);
        if (d->kind == Decl::Kind::Override) out_.overrides.push_back(d->var);
    }
    for (FuncInfo& info : infos_) {
        attempt([&] { body(info); });
        fn_ = nullptr;
        skipEval_ = 0;
    }
    if (!failed_) attempt([&] { finish(); });
    return !failed_;
}

// --- directives ----------------------------------------------------------------

void Checker::directives() {
    for (const Directive& d : in_.directives) {
        if (d.kind == Directive::Kind::Diagnostic) {
            diagnosticRule(d.diagnostic, nullptr);
            continue;
        }
        for (const Token& t : d.names) {
            if (d.kind == Directive::Kind::Enable) {
                enable(t.text, t.span);
                continue;
            }
            static constexpr std::string_view kFeatures[] = {
                "readonly_and_readwrite_storage_textures", "packed_4x8_integer_dot_product", "unrestricted_pointer_parameters",
                "pointer_composite_access", "texture_and_sampler_let", "subgroup_id",
            };
            const bool known = std::find(std::begin(kFeatures), std::end(kFeatures), t.text) != std::end(kFeatures) ||
                               (options_.uniformStandardLayout && t.text == "uniform_buffer_standard_layout");
            if (!known) fail(t.span, "there is no language feature " + quoted(t.text) + " here");
        }
    }
    for (const ScopedRule& s : in_.scoped) diagnosticRule(s.rule, &s.over);
}

void Checker::enable(std::string_view name, Span span) {
    struct Extension { std::string_view name; bool there; bool& on; };
    const Extension all[] = {
        {"f16", options_.f16, f16_}, {"clip_distances", options_.clipDistances, clipDistances_},
        {"dual_source_blending", options_.dualSourceBlending, dualSource_}, {"subgroups", options_.subgroups, subgroups_},
        {"primitive_index", options_.primitiveIndex, primitiveIndex_},
    };
    for (const Extension& e : all) {
        if (e.name != name) continue;
        if (!e.there) fail(span, "the extension " + quoted(name) + " is not enabled on this device");
        if (!e.on) out_.enabled.emplace_back(name);
        e.on = true;
        return;
    }
    fail(span, "there is no extension " + quoted(name));
}

void Checker::diagnosticRule(const Attribute& a, const Span* over) {
    DiagnosticFilter f;
    if (!severityOf(a, f.severity)) fail(a.span, "diagnostic takes a severity (error, warning, info or off) and a rule");
    const Syn* rule = a.args[1];
    f.rule = rule->kind == Syn::Kind::Member ? std::string(rule->args[0]->text) + "." + std::string(rule->text) : std::string(rule->text);
    if (rule->kind == Syn::Kind::Name && f.rule != "derivative_uniformity" && f.rule != "subgroup_uniformity") warn(rule->span, "there is no diagnostic rule " + quoted(f.rule));
    if (over) {
        out_.scopedFilters.push_back({std::move(f), *over});
        return;
    }
    for (const DiagnosticFilter& other : out_.filters)
        if (other.rule == f.rule && other.severity != f.severity) fail(a.span, "the diagnostic rule " + quoted(f.rule) + " is given two severities");
    out_.filters.push_back(std::move(f));
}

// --- declarations --------------------------------------------------------------

void Checker::collect() {
    for (Decl* d : in_.decls) {
        if (d->kind == Decl::Kind::ConstAssert || decls_.emplace(d->name, d).second) continue;
        report({d->span, quoted(d->name) + " is declared twice"});
    }
}

void Checker::resolve(Decl& d, Span use) {
    if (d.state == Decl::State::Done) return;
    if (d.state == Decl::State::Failed) throw CompileError{use, ""};
    if (d.state == Decl::State::Busy) fail(use, quoted(d.name) + " is defined by itself");
    d.state = Decl::State::Busy;
    FuncInfo* const fn = fn_;
    const int skip = skipEval_;
    fn_ = nullptr;
    skipEval_ = 0;
    try {
        Deeper deeper(*this, d.span);
        declaration(d);
        d.state = Decl::State::Done;
    } catch (const CompileError& e) {
        d.state = Decl::State::Failed;
        report(e);
    }
    fn_ = fn;
    skipEval_ = skip;
    if (d.state == Decl::State::Failed) throw CompileError{use, ""};
}

void Checker::declaration(Decl& d) {
    switch (d.kind) {
        case Decl::Kind::Const: return constant(d);
        case Decl::Kind::Override: return overrideConstant(d);
        case Decl::Kind::Var: return variable(d);
        case Decl::Kind::Struct: return structure(d);
        case Decl::Kind::Func: return signature(d);
        case Decl::Kind::Alias:
            allow(d.attributes, {}, "an alias");
            d.resolved = type(d.type);
            return;
        case Decl::Kind::ConstAssert:
            allow(d.attributes, {}, "a const_assert");
            constAssert(d.expr);
            return;
    }
}

void Checker::constAssert(const Syn* s) {
    const Expr* e = condition(s, "what const_assert takes");
    if (!e->isConst()) fail(e->span, "what const_assert takes has to be a constant");
    if (!e->value[0].i) fail(s->span, "const_assert failed");
}

void Checker::constant(Decl& d) {
    allow(d.attributes, {}, "a const");
    const Type* t = d.type ? type(d.type) : nullptr;
    const Expr* e = value(d.expr);
    if (t) e = convert(e, t, "the value");
    if (!e->isConst()) fail(e->span, "the value of a const has to be a constant");
    d.constant = e;
}

void Checker::overrideConstant(Decl& d) {
    allow(d.attributes, {"id"}, "an override");
    const Type* t = d.type ? type(d.type) : nullptr;
    const Expr* e = d.expr ? value(d.expr) : nullptr;
    if (e) e = t ? convert(e, t, "the value") : concrete(e);
    if (e && e->stage == Stage::Runtime) fail(e->span, "the value of an override has to be known before the shader runs");
    if (!t) t = e ? e->type : nullptr;
    if (!t) fail(d.span, quoted(d.name) + " needs a type or a value");
    if (!t->isScalar()) fail(d.span, "an override is a scalar, not " + typeName(t));
    Var& v = makeVar(d.name, Var::Kind::Override, t, d.span);
    v.access = Access::Read;
    v.init = e;
    if (const Attribute* id = find(d.attributes, "id")) {
        v.id = static_cast<int>(attributeInt(*id, 0, 65535));
        if (!overrideIds_.emplace(v.id, &v).second) fail(id->span, "the id " + std::to_string(v.id) + " is given twice");
    }
    d.var = &v;
}

void Checker::variable(Decl& d) {
    allow(d.attributes, {"group", "binding"}, "a variable");
    AddressSpace space = AddressSpace::Handle;
    Access access = Access::Read;
    if (!d.qualifiers.empty()) {
        const std::string_view name = enumerant(d.qualifiers[0], "an address space");
        space = name == "private" ? AddressSpace::Private : name == "workgroup" ? AddressSpace::Workgroup : name == "uniform" ? AddressSpace::Uniform
              : name == "storage" ? AddressSpace::Storage : AddressSpace::None;
        if (space == AddressSpace::None) fail(d.qualifiers[0]->span, quoted(name) + " is not an address space of a module's variables");
        if (space == AddressSpace::Private || space == AddressSpace::Workgroup) access = Access::ReadWrite;
        if (d.qualifiers.size() > 1) {
            const std::string_view mode = enumerant(d.qualifiers[1], "an access mode");
            if (space != AddressSpace::Storage || d.qualifiers.size() > 2) fail(d.qualifiers[1]->span, "only storage has an access mode written, and one");
            if (mode != "read" && mode != "read_write") fail(d.qualifiers[1]->span, "storage is read or read_write, not " + quoted(mode));
            access = mode == "read" ? Access::Read : Access::ReadWrite;
        }
    }
    const Type* t = d.type ? type(d.type) : nullptr;
    const Expr* e = d.expr ? value(d.expr) : nullptr;
    if (e) {
        if (space != AddressSpace::Private) fail(e->span, "only a private variable can have an initial value");
        e = t ? convert(e, t, "the initial value") : concrete(e);
        if (e->stage == Stage::Runtime) fail(e->span, "a module's variable starts with a value known before the shader runs");
        if (!t) t = e->type;
    }
    if (!t) fail(d.span, quoted(d.name) + " needs a type");

    const std::string cannot = "a variable in " + std::string(spelling(space)) + " cannot hold a " + typeName(t);
    switch (space) {
        case AddressSpace::Handle:
            if (!t->isHandle()) fail(d.span, quoted(d.name) + " needs an address space, as in var<private>");
            break;
        case AddressSpace::Private:
            if (!t->constructible) fail(d.span, cannot);
            break;
        case AddressSpace::Workgroup:
            if (!t->fixedFootprint) fail(d.span, cannot);
            break;
        case AddressSpace::Uniform:
            if (!t->constructible || !t->hostShareable) fail(d.span, cannot);
            if (!options_.uniformStandardLayout) uniformLayout(t, d.span);
            break;
        default:
            if (!t->hostShareable) fail(d.span, cannot);
            if (t->hasAtomic && access == Access::Read) fail(d.span, "storage with atomics has to be read_write");
            break;
    }

    const Attribute* group = find(d.attributes, "group");
    const Attribute* binding = find(d.attributes, "binding");
    const bool resource = space == AddressSpace::Handle || space == AddressSpace::Uniform || space == AddressSpace::Storage;
    if (resource && (!group || !binding)) fail(d.span, quoted(d.name) + " is a resource, and needs @group and @binding");
    if (!resource && (group || binding)) fail((group ? group : binding)->span, quoted(d.name) + " is no resource, and has no @group or @binding");

    Var& v = makeVar(d.name, Var::Kind::Memory, t, d.span);
    v.space = space;
    v.access = access;
    v.init = e;
    if (space != AddressSpace::Handle) v.reference = types_.reference(space, t, access);
    if (resource) {
        v.group = static_cast<int>(attributeInt(*group, 0, INT32_MAX));
        v.binding = static_cast<int>(attributeInt(*binding, 0, INT32_MAX));
    }
    d.var = &v;
}

// What std140 asks beyond a type's own layout.
void Checker::uniformLayout(const Type* t, Span span) const {
    if (t->isArray()) {
        if (t->stride % 16) fail(span, "in uniform an array's elements are a multiple of 16 bytes apart, and those of " + typeName(t) + " are " + std::to_string(t->stride));
        uniformLayout(t->element, span);
    }
    if (!t->isStruct()) return;
    const std::vector<StructMember>& members = t->def->members;
    for (size_t i = 0; i < members.size(); ++i) {
        const StructMember& m = members[i];
        const std::string name = quoted(t->def->name + "." + m.name);
        if ((m.type->isArray() || m.type->isStruct()) && m.offset % 16) fail(span, "in uniform " + name + " has to be at a multiple of 16 bytes, not at " + std::to_string(m.offset) + ": give it @align(16)");
        if (m.type->isStruct() && i + 1 < members.size() && members[i + 1].offset - m.offset < roundUp(16, m.type->size))
            fail(span, "in uniform the member after " + name + " has to be " + std::to_string(roundUp(16, m.type->size)) + " bytes from it: give it @align(16)");
        uniformLayout(m.type, span);
    }
}

void Checker::structure(Decl& d) {
    allow(d.attributes, {}, "a structure");
    if (d.members.empty()) fail(d.span, "a structure has at least one member");
    StructDef& def = out_.structDefs.emplace_back();
    def.name = std::string(d.name);
    def.span = d.span;
    for (size_t i = 0; i < d.members.size(); ++i) {
        const SynMember& m = d.members[i];
        allow(m.attributes, {"align", "size", "location", "builtin", "blend_src", "interpolate", "invariant"}, "a structure's member");
        if (def.find(m.name) >= 0) fail(m.span, "there are two members " + quoted(m.name));
        const Type* t = type(m.type);
        const bool last = i + 1 == d.members.size();
        const bool plain = t->constructible || (t->hasAtomic && t->fixedFootprint && !t->countExpr) || (t->isRuntimeArray() && last);
        if (!plain) fail(m.span, t->isRuntimeArray() ? "a runtime-sized array is the last member of its structure" : "a structure cannot have a member of type " + typeName(t));
        StructMember member;
        member.name = std::string(m.name);
        member.type = t;
        member.span = m.span;
        if (const Attribute* a = find(m.attributes, "align")) {
            const int64_t n = attributeInt(*a, 1, INT32_MAX);
            if (!std::has_single_bit(static_cast<uint64_t>(n))) fail(a->span, "@align takes a power of two, not " + std::to_string(n));
            if (n < t->align) fail(a->span, "@align cannot be less than the type's own, " + std::to_string(t->align));
            member.align = static_cast<uint32_t>(n);
        }
        if (const Attribute* a = find(m.attributes, "size")) {
            if (t->isRuntimeArray()) fail(a->span, "a runtime-sized array has no @size");
            member.size = static_cast<uint32_t>(attributeInt(*a, 1, INT32_MAX));
            if (member.size < t->size) fail(a->span, "@size cannot be less than the type's own, " + std::to_string(t->size));
        }
        member.io = ioAttributes(m.attributes, t, m.span);
        def.members.push_back(std::move(member));
    }
    TypeTable::layOut(def);
    if (def.size == UINT32_MAX) fail(d.span, "the structure is too large");
    d.resolved = types_.structure(&def);
}

// --- functions -------------------------------------------------------------------

void Checker::signature(Decl& d) {
    allow(d.attributes, {"vertex", "fragment", "compute", "workgroup_size", "must_use", "diagnostic"}, "a function");
    Func& f = out_.funcs.emplace_back();
    f.name = std::string(d.name);
    f.span = d.span;
    for (const Attribute& a : d.attributes) {
        const ShaderStage stage = a.name == "vertex" ? ShaderStage::Vertex : a.name == "fragment" ? ShaderStage::Fragment : a.name == "compute" ? ShaderStage::Compute : ShaderStage::None;
        if (stage != ShaderStage::None) {
            if (f.stage != ShaderStage::None) fail(a.span, "a function is an entry point of one stage");
            f.stage = stage;
        }
        if (a.name == "diagnostic") {
            const Span over{a.span.begin, d.end.end};
            diagnosticRule(a, &over);
        }
    }
    const bool entry = f.stage != ShaderStage::None;
    const auto io = [&](const Attributes& attributes, const Type* t, Span span, const char* what) {
        allow(attributes, {"location", "builtin", "blend_src", "interpolate", "invariant"}, what);
        if (!entry && !attributes.empty()) fail(attributes[0].span, "only an entry point's " + std::string("parameters and result have attributes"));
        return ioAttributes(attributes, t, span);
    };

    for (const SynMember& m : d.members) {
        const Type* t = type(m.type);
        if (!t->constructible && (entry || (!t->isPointer() && !t->isHandle()))) fail(m.span, "a parameter " + std::string(entry ? "of an entry point " : "") + "cannot be a " + typeName(t));
        for (const Var* p : f.params)
            if (p->name == m.name) fail(m.span, "there are two parameters " + quoted(m.name));
        Var& v = makeVar(m.name, Var::Kind::Param, t, m.span);
        v.access = Access::Read;
        v.index = static_cast<int>(f.params.size());
        v.io = io(m.attributes, t, m.span, "a parameter");
        f.params.push_back(&v);
    }
    f.result = types_.basic(TypeKind::Void);
    if (d.type) {
        f.result = type(d.type);
        if (!f.result->constructible) fail(d.type->span, "a function cannot return a " + typeName(f.result));
        f.resultIo = io(d.resultAttributes, f.result, d.type->span, "a result");
    }
    f.mustUse = find(d.attributes, "must_use") != nullptr;
    if (f.mustUse && !d.type) fail(d.span, "@must_use is of a function that returns something");

    const Attribute* size = find(d.attributes, "workgroup_size");
    if (size && f.stage != ShaderStage::Compute) fail(size->span, "only a compute entry point has a @workgroup_size");
    if (!size && f.stage == ShaderStage::Compute) fail(d.span, "a compute entry point needs a @workgroup_size");
    if (size) {
        if (size->args.empty() || size->args.size() > 3) fail(size->span, "@workgroup_size takes one to three numbers");
        const Type* common = nullptr;
        for (const Syn* s : size->args) {
            const Expr* e = value(s);
            common = common ? commonScalar(common, e->type) : e->type;
            if (!common || !common->isInteger()) fail(e->span, "the sizes of a workgroup are all i32 or all u32");
            if (e->stage == Stage::Runtime) fail(e->span, "a workgroup's size has to be known before the shader runs");
            if (e->isConst() && e->value[0].i < 1) fail(e->span, "a workgroup's size is at least 1");
        }
        common = types_.concrete(common);
        for (size_t i = 0; i < 3; ++i) f.workgroupSize[i] = i < size->args.size() ? convert(value(size->args[i]), common, "the size") : constInt(common, 1, size->span);
    }
    FuncInfo& info = infos_.emplace_back();
    info.func = &f;
    info.decl = &d;
    infoOf_[&f] = &info;
    d.func = &f;
}

void Checker::body(FuncInfo& info) {
    fn_ = &info;
    info.scopes.emplace_back();
    for (const Var* p : info.func->params) declareLocal(p->name, p->span, {nullptr, p});
    info.order = static_cast<uint32_t>(info.func->params.size());
    const unsigned ends = statements(info.decl->body, info.func->body);
    if (info.func->result->kind != TypeKind::Void && (ends & kNext)) fail(info.decl->end, quoted(info.func->name) + " can end without returning a " + typeName(info.func->result));
    info.scopes.clear();
}

// --- attributes -------------------------------------------------------------------

void Checker::allow(const Attributes& attributes, std::initializer_list<std::string_view> names, const char* what) const {
    for (size_t i = 0; i < attributes.size(); ++i) {
        const Attribute& a = attributes[i];
        if (std::find(names.begin(), names.end(), a.name) == names.end()) fail(a.span, "@" + std::string(a.name) + " is not an attribute of " + what);
        static constexpr std::string_view kBare[] = {"vertex", "fragment", "compute", "must_use", "invariant"};
        const bool bare = std::find(std::begin(kBare), std::end(kBare), a.name) != std::end(kBare);
        if (bare != a.args.empty()) fail(a.span, "@" + std::string(a.name) + (bare ? " takes nothing" : " needs a value"));
        for (size_t j = 0; j < i; ++j)
            if (attributes[j].name == a.name && a.name != "diagnostic") fail(a.span, "@" + std::string(a.name) + " is written twice");
    }
}

const Attribute* Checker::find(const Attributes& attributes, std::string_view name) {
    for (const Attribute& a : attributes)
        if (a.name == name) return &a;
    return nullptr;
}

int64_t Checker::attributeInt(const Attribute& a, int64_t least, int64_t most) {
    if (a.args.size() != 1) fail(a.span, "@" + std::string(a.name) + " takes one number");
    const Expr* e = value(a.args[0]);
    if (!e->isConst() || !e->type->isInteger()) fail(e->span, "@" + std::string(a.name) + " takes a constant integer");
    const int64_t n = e->value[0].i;
    if (n < least || n > most) fail(e->span, "@" + std::string(a.name) + " is from " + std::to_string(least) + " to " + std::to_string(most) + ", not " + std::to_string(n));
    return n;
}

// A word with a meaning of its own there, whatever the module calls by it.
std::string_view Checker::attributeWord(const Attribute& a, size_t i) const {
    if (i >= a.args.size() || a.args[i]->kind != Syn::Kind::Name || a.args[i]->templated) fail(a.span, "@" + std::string(a.name) + " takes a name");
    return a.args[i]->text;
}

IoAttributes Checker::ioAttributes(const Attributes& attributes, const Type* t, Span span) {
    IoAttributes io;
    if (const Attribute* a = find(attributes, "location")) {
        io.location = static_cast<int>(attributeInt(*a, 0, INT32_MAX));
        if (!(t->isScalar() || t->isVector()) || !t->scalar->isNumeric()) fail(span, "what is at a location is a number or a vector, not " + typeName(t));
    }
    if (const Attribute* a = find(attributes, "builtin")) {
        if (io.location >= 0) fail(a->span, "@builtin and @location do not go together");
        if (a->args.size() != 1) fail(a->span, "@builtin takes one name");
        const std::string_view name = attributeWord(*a, 0);
        io.builtin = builtinValue(name);
        if (io.builtin == BuiltinValue::None) fail(a->span, "there is no built-in value " + quoted(name));
        const char* const needs = io.builtin == BuiltinValue::ClipDistances ? (clipDistances_ ? nullptr : "clip_distances")
                                : io.builtin == BuiltinValue::PrimitiveIndex ? (primitiveIndex_ ? nullptr : "primitive_index")
                                : io.builtin >= BuiltinValue::SubgroupInvocationId ? (subgroups_ ? nullptr : "subgroups") : nullptr;
        if (needs) fail(a->span, quoted(name) + " needs 'enable " + needs + ";'");
    }
    if (const Attribute* a = find(attributes, "blend_src")) {
        if (!dualSource_) fail(a->span, "@blend_src needs 'enable dual_source_blending;'");
        if (io.location < 0) fail(a->span, "@blend_src needs a @location");
        io.blendSrc = static_cast<int>(attributeInt(*a, 0, 1));
    }
    if (const Attribute* a = find(attributes, "invariant")) {
        if (io.builtin != BuiltinValue::Position) fail(a->span, "@invariant is of the built-in value position");
        io.invariant = true;
    }
    if (const Attribute* a = find(attributes, "interpolate")) {
        if (io.location < 0) fail(a->span, "@interpolate needs a @location");
        if (a->args.size() > 2) fail(a->span, "@interpolate takes a type and a sampling");
        const std::string_view how = attributeWord(*a, 0);
        const std::string_view where = a->args.size() == 2 ? attributeWord(*a, 1) : how == "flat" ? "first" : "center";
        io.interpolated = true;
        if (how == "flat") {
            io.interpolation = Interpolation::Flat;
            if (where != "first" && where != "either") fail(a->span, "flat goes with first or either, not " + quoted(where));
            io.sampling = where == "first" ? Sampling::First : Sampling::Either;
        } else {
            if (how != "perspective" && how != "linear") fail(a->span, "there is no interpolation " + quoted(how));
            if (where != "center" && where != "centroid" && where != "sample") fail(a->span, quoted(how) + " goes with center, centroid or sample, not " + quoted(where));
            io.interpolation = how == "linear" ? Interpolation::Linear : Interpolation::Perspective;
            io.sampling = where == "center" ? Sampling::Center : where == "centroid" ? Sampling::Centroid : Sampling::Sample;
        }
    }
    return io;
}

} // namespace bro::webgpu::wgsl
