// What is known once every function is: the order they go in, what a call does
// to the caller, and what each entry point shows to a pipeline.

#include "webgpu/wgsl/wgsl_checker.h"

#include <algorithm>

namespace bro::webgpu::wgsl {

namespace {

std::string quoted(std::string_view s) { return "'" + std::string(s) + "'"; }

const char* stageName(ShaderStage s) { return s == ShaderStage::Vertex ? "vertex" : s == ShaderStage::Fragment ? "fragment" : "compute"; }

// Where each built-in value is, and what it is: f, u, b with a width.
struct BuiltinPlace {
    BuiltinValue value;
    ShaderStage stage;
    bool input;
    char scalar;
    int width;
};
constexpr BuiltinPlace kPlaces[] = {
    {BuiltinValue::VertexIndex, ShaderStage::Vertex, true, 'u', 1},
    {BuiltinValue::InstanceIndex, ShaderStage::Vertex, true, 'u', 1},
    {BuiltinValue::Position, ShaderStage::Vertex, false, 'f', 4},
    {BuiltinValue::Position, ShaderStage::Fragment, true, 'f', 4},
    {BuiltinValue::ClipDistances, ShaderStage::Vertex, false, 'c', 1},
    {BuiltinValue::FrontFacing, ShaderStage::Fragment, true, 'b', 1},
    {BuiltinValue::FragDepth, ShaderStage::Fragment, false, 'f', 1},
    {BuiltinValue::PrimitiveIndex, ShaderStage::Fragment, true, 'u', 1},
    {BuiltinValue::SampleIndex, ShaderStage::Fragment, true, 'u', 1},
    {BuiltinValue::SampleMask, ShaderStage::Fragment, true, 'u', 1},
    {BuiltinValue::SampleMask, ShaderStage::Fragment, false, 'u', 1},
    {BuiltinValue::LocalInvocationId, ShaderStage::Compute, true, 'u', 3},
    {BuiltinValue::LocalInvocationIndex, ShaderStage::Compute, true, 'u', 1},
    {BuiltinValue::GlobalInvocationId, ShaderStage::Compute, true, 'u', 3},
    {BuiltinValue::WorkgroupId, ShaderStage::Compute, true, 'u', 3},
    {BuiltinValue::NumWorkgroups, ShaderStage::Compute, true, 'u', 3},
    {BuiltinValue::SubgroupInvocationId, ShaderStage::Compute, true, 'u', 1},
    {BuiltinValue::SubgroupInvocationId, ShaderStage::Fragment, true, 'u', 1},
    {BuiltinValue::SubgroupSize, ShaderStage::Compute, true, 'u', 1},
    {BuiltinValue::SubgroupSize, ShaderStage::Fragment, true, 'u', 1},
    {BuiltinValue::SubgroupId, ShaderStage::Compute, true, 'u', 1},
    {BuiltinValue::NumSubgroups, ShaderStage::Compute, true, 'u', 1},
};

void addOnce(std::vector<const Var*>& to, const Var* v) {
    if (std::find(to.begin(), to.end(), v) == to.end()) to.push_back(v);
}

// Whether what a function does to a variable is seen outside it.
bool outlives(const Var* v) { return v->kind == Var::Kind::Param || v->space != AddressSpace::Function; }

const IoSlot* slotOf(const std::vector<IoSlot>& slots, BuiltinValue b) {
    for (const IoSlot& s : slots)
        if (s.io.builtin == b) return &s;
    return nullptr;
}

} // namespace

bool Checker::finish() {
    for (FuncInfo& info : infos_)
        if (!info.visit) visit(info);
    for (FuncInfo& info : infos_)
        if (info.func->stage != ShaderStage::None) entryPoint(info);
    return true;
}

void Checker::visit(FuncInfo& info) {
    Deeper deeper(*this, info.func->span);
    info.visit = 1;
    for (const Expr* call : info.calls) {
        FuncInfo& callee = *infoOf_.at(call->func);
        if (callee.visit == 1) fail(call->span, quoted(callee.func->name) + " calls itself, by way of this");
        if (!callee.visit) visit(callee);
        checkCall(info, *call);
    }
    info.visit = 2;
    out_.functions.push_back(info.func);
}

// The callee is known by now: what it does, the caller does.
void Checker::checkCall(FuncInfo& info, const Expr& call) {
    const FuncInfo& callee = *infoOf_.at(call.func);
    if ((info.stages & callee.stages) != info.stages) {
        info.stages &= callee.stages;
        info.limitedBy = callee.limitedBy;
        info.limitedAt = call.span;
    }
    info.discards = info.discards || callee.discards;
    info.subgroups = info.subgroups || callee.subgroups;

    const auto passed = [&](const Var* v) { return v->kind == Var::Kind::Param ? call.args[static_cast<size_t>(v->index)] : nullptr; };
    for (const SampledPair& p : callee.sampled) {
        const Expr* texture = passed(p.texture);
        const Expr* sampler = passed(p.sampler);
        const SampledPair pair{texture ? texture->var : p.texture, sampler ? sampler->var : p.sampler};
        if (std::find(info.sampled.begin(), info.sampled.end(), pair) == info.sampled.end()) info.sampled.push_back(pair);
    }
    const auto carry = [&](const std::set<const Var*>& from, std::set<const Var*>& to) {
        for (const Var* v : from) {
            if (!outlives(v)) continue;
            const Expr* arg = passed(v);
            if (const Var* root = arg ? rootOf(arg) : v) to.insert(root);
        }
    };
    carry(callee.reads, info.reads);
    carry(callee.writes, info.writes);

    // Two ways to one variable may not be used where one of them writes.
    for (size_t i = 0; i < call.args.size(); ++i) {
        if (!call.args[i]->type->isPointer()) continue;
        const Var* root = rootOf(call.args[i]);
        const Var* p = call.func->params[i];
        const bool writes = callee.writes.count(p) != 0, touches = writes || callee.reads.count(p);
        if (!root || !touches) continue;
        const std::string twice = "this pointer and another way " + quoted(call.func->name) + " has to " + quoted(root->name) + " are to one variable, and one of them writes it";
        if (callee.writes.count(root) || (writes && callee.reads.count(root))) fail(call.args[i]->span, twice);
        for (size_t j = 0; j < i; ++j) {
            if (!call.args[j]->type->isPointer() || rootOf(call.args[j]) != root) continue;
            const Var* q = call.func->params[j];
            const bool otherWrites = callee.writes.count(q) != 0;
            if (otherWrites || (writes && callee.reads.count(q))) fail(call.args[i]->span, twice);
        }
    }
}

// --- entry points --------------------------------------------------------------

void Checker::entryPoint(FuncInfo& info) {
    const Func& f = *info.func;
    const unsigned stage = f.stage == ShaderStage::Vertex ? kVertex : f.stage == ShaderStage::Fragment ? kFragment : kCompute;
    if (!(info.stages & stage)) fail(info.limitedAt, info.limitedBy + " cannot be used in a " + stageName(f.stage) + " shader, which " + quoted(f.name) + " is");

    EntryPoint& e = out_.entryPoints.emplace_back();
    e.name = f.name;
    e.stage = f.stage;
    e.func = &f;
    e.sampled = info.sampled;
    e.usesDiscard = info.discards;
    e.usesSubgroups = info.subgroups;
    for (const Var* p : f.params) ioSlots(e, p->type, p->io, p->name, p->span, p->index);
    if (f.result->kind != TypeKind::Void) ioSlots(e, f.result, f.resultIo, "", f.span, -1);
    if (f.stage == ShaderStage::Vertex && !e.output(BuiltinValue::Position)) fail(f.span, "a vertex shader has to give @builtin(position)");
    const auto blended = [&](int source) {
        return std::find_if(e.outputs.begin(), e.outputs.end(), [&](const IoSlot& s) { return s.io.blendSrc == source; });
    };
    if (const auto first = blended(0), second = blended(1); first != e.outputs.end() || second != e.outputs.end()) {
        if (first == e.outputs.end() || second == e.outputs.end() || first->type != second->type) fail(f.span, "@blend_src(0) and @blend_src(1) go together, and are of one type");
        for (const IoSlot& s : e.outputs)
            if (s.io.location >= 0 && s.io.blendSrc < 0) fail(f.span, "with @blend_src no other output is at a location");
    }

    std::vector<const Func*> reached = {&f};
    for (size_t i = 0; i < reached.size(); ++i)
        for (const Func* callee : reached[i]->calls)
            if (std::find(reached.begin(), reached.end(), callee) == reached.end()) reached.push_back(callee);
    for (const Func* r : reached)
        for (const Var* v : r->globals) {
            if (v->kind == Var::Kind::Override) {
                addOnce(e.overrides, v);
            } else {
                addOnce(v->isResource() ? e.resources : v->space == AddressSpace::Private ? e.privates : e.workgroupVars, v);
            }
        }
    std::sort(e.resources.begin(), e.resources.end(), [](const Var* a, const Var* b) { return a->group != b->group ? a->group < b->group : a->binding < b->binding; });
    for (size_t i = 1; i < e.resources.size(); ++i) {
        const Var* a = e.resources[i - 1];
        const Var* b = e.resources[i];
        if (a->group == b->group && a->binding == b->binding) fail(b->span, quoted(a->name) + " and " + quoted(b->name) + ", which " + quoted(f.name) + " uses, are at one group and binding");
    }

    const std::vector<const Var*> named = e.overrides;
    for (const Var* v : named) overridesOf(v->init, e.overrides);
    for (const std::vector<const Var*>* vars : {&e.privates, &e.workgroupVars})
        for (const Var* v : *vars) {
            overridesOf(v->type, e.overrides);
            overridesOf(v->init, e.overrides);
        }
    for (const Expr* size : f.workgroupSize) overridesOf(size, e.overrides);
}

void Checker::overridesOf(const Expr* e, std::vector<const Var*>& out) const {
    if (!e || e->stage != Stage::Override) return;
    if (e->kind == Expr::Kind::Var && std::find(out.begin(), out.end(), e->var) == out.end()) {
        out.push_back(e->var);
        overridesOf(e->var->init, out);
    }
    for (const Expr* a : e->args) overridesOf(a, out);
}

// Only an array on its own is sized by an override, never a part of a type.
void Checker::overridesOf(const Type* t, std::vector<const Var*>& out) const {
    if (t->isArray()) overridesOf(t->countExpr, out);
}

void Checker::ioSlots(EntryPoint& e, const Type* t, const IoAttributes& io, const std::string& name, Span span, int param) {
    if (!t->isStruct() || io.any()) {
        ioSlot(e, {name, t, io, param, -1}, span);
        return;
    }
    for (size_t i = 0; i < t->def->members.size(); ++i) {
        const StructMember& m = t->def->members[i];
        ioSlot(e, {m.name, m.type, m.io, param, static_cast<int>(i)}, m.span.end ? m.span : span);
    }
}

void Checker::ioSlot(EntryPoint& e, IoSlot slot, Span span) const {
    const bool input = slot.param >= 0;
    const std::string what = std::string(input ? "an input" : "an output") + " of the " + stageName(e.stage) + " shader " + quoted(e.name);
    if (!slot.io.any()) fail(span, what + " needs a @location or a @builtin");
    std::vector<IoSlot>& slots = input ? e.inputs : e.outputs;
    if (slot.io.builtin != BuiltinValue::None) {
        const std::string name = quoted(spelling(slot.io.builtin));
        const BuiltinPlace* place = nullptr;
        for (const BuiltinPlace& p : kPlaces)
            if (p.value == slot.io.builtin && p.stage == e.stage && p.input == input) place = &p;
        if (!place) fail(span, name + " cannot be " + what);
        const Type* t = slot.type;
        if (place->scalar == 'c') {
            if (!t->isArray() || t->element != types_.f32() || !t->count || t->count > options_.maxClipDistances)
                fail(span, name + " is an array<f32, N> of at most " + std::to_string(options_.maxClipDistances) + ", not " + typeName(t));
        } else {
            const Type* scalar = place->scalar == 'f' ? types_.f32() : place->scalar == 'u' ? types_.u32() : types_.boolean();
            const Type* wanted = types_.vec(scalar, place->width);
            if (t != wanted) fail(span, name + " is " + typeName(wanted) + ", not " + typeName(t));
        }
        if (slotOf(slots, slot.io.builtin)) fail(span, name + " is there twice");
    } else {
        if (e.stage == ShaderStage::Compute) fail(span, "a compute shader has nothing at a @location");
        const bool between = (e.stage == ShaderStage::Fragment) == input;
        if (between && slot.type->scalar->isInteger() && slot.io.interpolation != Interpolation::Flat) fail(span, what + " that is of integers needs @interpolate(flat)");
        if (slot.io.blendSrc >= 0 && (e.stage != ShaderStage::Fragment || input || slot.io.location)) fail(span, "@blend_src is of a fragment shader's output at location 0");
        for (const IoSlot& s : slots)
            if (s.io.location == slot.io.location && s.io.blendSrc == slot.io.blendSrc) fail(span, "location " + std::to_string(slot.io.location) + " is taken by " + quoted(s.name));
    }
    slots.push_back(std::move(slot));
}

// --- the module -------------------------------------------------------------------

const IoSlot* EntryPoint::input(BuiltinValue b) const { return slotOf(inputs, b); }
const IoSlot* EntryPoint::output(BuiltinValue b) const { return slotOf(outputs, b); }

const EntryPoint* Module::entryPoint(std::string_view name) const {
    for (const EntryPoint& e : entryPoints)
        if (e.name == name) return &e;
    return nullptr;
}

Message Module::locate(Span span, Severity severity, std::string text) const {
    Message m;
    m.severity = severity;
    m.text = std::move(text);
    uint64_t units = 0, lineStart = 0;
    uint32_t line = 1;
    const size_t begin = std::min<size_t>(span.begin, source.size()), end = std::min<size_t>(std::max(span.begin, span.end), source.size());
    const auto byte = [&](size_t i) { return i < source.size() ? static_cast<unsigned char>(source[i]) : 0u; };
    size_t i = 0;
    // One code point: a surrogate pair for one of four bytes, nothing for the rest of any.
    const auto step = [&] {
        const unsigned c = byte(i);
        if ((c & 0xC0) != 0x80) units += c >= 0xF0 ? 2 : 1;
        const bool ends = (c >= 0x0A && c <= 0x0C) || (c == 0x0D && byte(i + 1) != 0x0A) || (c == 0x85 && i && byte(i - 1) == 0xC2) ||
                          ((c == 0xA8 || c == 0xA9) && i > 1 && byte(i - 1) == 0x80 && byte(i - 2) == 0xE2);
        ++i;
        return ends;
    };
    while (i < begin)
        if (step()) {
            ++line;
            lineStart = units;
        }
    m.line = line;
    m.column = static_cast<uint32_t>(units - lineStart + 1);
    m.offset = units;
    while (i < end) step();
    m.length = units - m.offset;
    return m;
}

const Var* rootOf(const Expr* e) {
    while (e) {
        switch (e->kind) {
            case Expr::Kind::Var:
                if (e->var->kind != Var::Kind::Let) return e->var;
                e = e->var->type->isPointer() ? e->var->init : nullptr;
                break;
            case Expr::Kind::AddressOf:
            case Expr::Kind::Deref:
            case Expr::Kind::Member:
            case Expr::Kind::Index: e = e->args[0]; break;
            default: return nullptr;
        }
    }
    return nullptr;
}

std::unique_ptr<Module> compile(std::string_view source, const Options& options, std::vector<Message>& messages) {
    auto made = std::make_unique<Module>();
    made->source = std::string(source);
    Syntax syntax;
    try {
        parseSyntax(made->source, syntax);
    } catch (const CompileError& e) {
        messages.push_back(made->locate(e.span, Severity::Error, e.text));
        return nullptr;
    }
    Checker checker(syntax, options, *made, messages);
    if (!checker.run()) return nullptr;
    return made;
}

} // namespace bro::webgpu::wgsl
