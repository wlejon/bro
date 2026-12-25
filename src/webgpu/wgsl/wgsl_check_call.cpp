// What a name with parentheses after it can be: a function of the module's, a
// built-in one, or a value made of others.

#include "webgpu/wgsl/wgsl_builtins.h"
#include "webgpu/wgsl/wgsl_checker.h"
#include "webgpu/wgsl/wgsl_fold.h"

#include <algorithm>

namespace bro::webgpu::wgsl {

namespace {

constexpr uint64_t kMaxComponents = 1u << 20;  // in one constant

std::string quoted(std::string_view s) { return "'" + std::string(s) + "'"; }

std::string typeList(const std::vector<const Expr*>& args) {
    std::string s = "(";
    for (const Expr* a : args) s += (s.size() > 1 ? ", " : "") + typeName(a->type);
    return s + ")";
}

bool allConst(const std::vector<const Expr*>& args) {
    return std::all_of(args.begin(), args.end(), [](const Expr* e) { return e->isConst(); });
}

} // namespace

std::vector<const Expr*> Checker::arguments(const Syn* s) {
    std::vector<const Expr*> out;
    for (size_t i = 1; i < s->args.size(); ++i) out.push_back(value(s->args[i]));
    return out;
}

const Expr* Checker::callExpr(const Syn* s) {
    const Syn* name = s->args[0];
    if (local(name->text)) fail(name->span, quoted(name->text) + " is a value, and cannot be called");
    if (Decl* d = global(name->text)) {
        resolve(*d, name->span);
        if (d->func) return userCall(*d, s);
        if (!d->resolved) fail(name->span, quoted(name->text) + " is a value, and cannot be called");
        return construct(type(name), arguments(s), s->span);
    }
    if (name->text == "bitcast") return bitcast(s);
    if (isBuiltinFunction(name->text)) return builtinCall(s);
    if (!name->templated)
        if (const Expr* e = infer(s)) return e;
    if (!predeclared(name)) fail(name->span, "there is no function or type " + quoted(name->text));
    return construct(type(name), arguments(s), s->span);
}

const Expr* Checker::userCall(Decl& d, const Syn* s) {
    if (s->args[0]->templated) fail(s->args[0]->span, quoted(d.name) + " takes no template list");
    if (!fn_) fail(s->span, "a module-scope expression cannot call " + quoted(d.name));
    if (d.func->stage != ShaderStage::None) fail(s->span, quoted(d.name) + " is an entry point, and cannot be called");
    std::vector<const Expr*> args = arguments(s);
    if (args.size() != d.func->params.size())
        fail(s->span, quoted(d.name) + " takes " + std::to_string(d.func->params.size()) + " arguments, not " + std::to_string(args.size()));
    for (size_t i = 0; i < args.size(); ++i) args[i] = convert(args[i], d.func->params[i]->type, "the argument");
    Expr* e = node(Expr::Kind::Call, d.func->result, s->span, std::move(args));
    e->func = d.func;
    e->stage = Stage::Runtime;
    std::vector<const Func*>& calls = fn_->func->calls;
    if (std::find(calls.begin(), calls.end(), d.func) == calls.end()) calls.push_back(d.func);
    fn_->calls.push_back(e);
    return e;
}

// --- built-in functions --------------------------------------------------------

const Expr* Checker::builtinCall(const Syn* s) {
    const Syn* name = s->args[0];
    if (name->templated) fail(name->span, quoted(name->text) + " takes no template list");
    std::vector<const Expr*> args = arguments(s);
    std::optional<BuiltinMatch> m = matchBuiltin(types_, name->text, args, !allConst(args));
    if (!m) fail(s->span, quoted(name->text) + " does not take " + typeList(args));
    if (m->fn >= Fn::SubgroupAdd && !subgroups_) fail(s->span, quoted(name->text) + " needs 'enable subgroups;'");
    for (size_t i = 0; i < args.size(); ++i) args[i] = convert(args[i], m->params[i], "the argument");

    Expr* e = node(Expr::Kind::Builtin, m->result, s->span, std::move(args));
    e->fn = m->fn;
    e->texture = m->texture;
    if (isFoldable(m->fn)) {
        checkBuiltin(*e);
        return folded(e);
    }
    e->stage = Stage::Runtime;
    checkBuiltin(*e);
    limit(stagesOf(m->fn), quoted(name->text), s->span);
    if (!fn_) return e;
    if (m->fn >= Fn::SubgroupAdd) fn_->subgroups = true;
    if (e->texture.sampler >= 0) {
        const SampledPair pair{e->args[static_cast<size_t>(e->texture.texture)]->var, e->args[static_cast<size_t>(e->texture.sampler)]->var};
        if (std::find(fn_->sampled.begin(), fn_->sampled.end(), pair) == fn_->sampled.end()) fn_->sampled.push_back(pair);
    }
    if (m->fn >= Fn::WorkgroupUniformLoad && m->fn <= Fn::AtomicCompareExchangeWeak)
        if (const Var* root = rootOf(e->args[0])) {
            if (m->fn != Fn::AtomicStore) fn_->reads.insert(root);
            if (m->fn != Fn::AtomicLoad && m->fn != Fn::WorkgroupUniformLoad) fn_->writes.insert(root);
        }
    return e;
}

// What a function asks of the arguments that are constant, where not all are.
void Checker::checkBuiltin(const Expr& e) const {
    if (skipEval_) return;
    const auto within = [&](int8_t slot, int64_t least, int64_t most, const char* what) {
        if (slot < 0) return;
        const Expr* a = e.args[static_cast<size_t>(slot)];
        if (!a->isConst()) fail(a->span, std::string(what) + " has to be a constant");
        for (const Scalar v : a->value)
            if (v.i < least || v.i > most) fail(a->span, std::string(what) + " is from " + std::to_string(least) + " to " + std::to_string(most) + ", not " + std::to_string(v.i));
    };
    within(e.texture.offset, -8, 7, "an offset");
    within(e.texture.component, 0, 3, "a component");
    if (e.fn == Fn::SubgroupBroadcast) within(1, 0, 127, "the invocation's number");
    if (e.fn == Fn::QuadBroadcast) within(1, 0, 3, "the invocation's number");
    if (e.stage == Stage::Const) return;
    if (e.fn == Fn::ExtractBits || e.fn == Fn::InsertBits) {
        const Expr* count = e.args.back();
        const Expr* offset = e.args[e.args.size() - 2];
        const int64_t o = offset->isConst() ? offset->value[0].i : 0, n = count->isConst() ? count->value[0].i : 0;
        if (o + n > 32) fail(e.span, "the offset and the count are more than 32 together");
    }
    if (e.fn == Fn::Clamp && e.args[1]->isConst() && e.args[2]->isConst()) {
        const bool f = e.type->scalar->isFloat();
        for (size_t i = 0; i < e.args[1]->value.size(); ++i) {
            const Scalar low = e.args[1]->value[i], high = e.args[2]->value[i];
            if (f ? high.f < low.f : high.i < low.i) fail(e.span, "clamp's low is above its high");
        }
    }
}

const Expr* Checker::bitcast(const Syn* s) {
    const Syn* name = s->args[0];
    argumentCount(name, 1, 1);
    const Type* to = type(name->args[0]);
    const std::vector<const Expr*> args = arguments(s);
    if (args.size() != 1) fail(s->span, "bitcast takes one argument");
    const Expr* a = args[0];
    if (a->type->kind == TypeKind::AbstractInt && to->kind == TypeKind::U32 && a->value[0].i > INT32_MAX) a = convert(a, to, "the argument");
    a = concrete(a);
    const auto plain = [](const Type* t) { return (t->isScalar() || t->isVector()) && t->scalar->isNumeric(); };
    if (!plain(to) || !plain(a->type) || to->size != a->type->size) fail(s->span, "the bits of " + typeName(a->type) + " cannot be " + typeName(to));
    if (a->type == to) return a;
    return folded(node(Expr::Kind::Bitcast, to, s->span, {a}));
}

// --- values made of values -------------------------------------------------------

const Expr* Checker::infer(const Syn* s) {
    const Syn* name = s->args[0];
    int cols = 0, rows = 0;
    char suffix = '\0';
    const bool vector = vectorName(name->text, rows, suffix), matrix = !vector && matrixName(name->text, cols, rows, suffix), array = name->text == "array";
    if ((!vector && !matrix && !array) || suffix) return nullptr;
    std::vector<const Expr*> args = arguments(s);
    if (args.empty()) {
        if (vector) return construct(types_.vec(types_.basic(TypeKind::AbstractInt), rows), {}, s->span);
        fail(s->span, quoted(name->text) + " needs a type or a value to be made of");
    }
    if (array) {
        const Type* element = args[0]->type;
        for (const Expr* a : args) {
            if (conversionRank(a->type, element) >= 0) continue;
            if (conversionRank(element, a->type) < 0) fail(a->span, "the array's elements are of " + typeName(element) + " and of " + typeName(a->type));
            element = a->type;
        }
        if (!element->constructible) fail(s->span, "an array cannot have elements of type " + typeName(element));
        const Type* t = types_.array(element, static_cast<uint32_t>(args.size()));
        return construct(t, std::move(args), s->span);
    }
    const Type* scalar = args[0]->type->scalar;
    for (const Expr* a : args) {
        scalar = commonScalar(scalar, a->type->scalar);
        if (!scalar) fail(a->span, quoted(name->text) + " cannot be made of " + typeList(args));
    }
    if (vector) return construct(types_.vec(scalar, rows), std::move(args), s->span);
    if (scalar->kind == TypeKind::AbstractInt) scalar = types_.basic(TypeKind::AbstractFloat);
    if (!scalar->isFloat()) fail(s->span, "a matrix is of floats, not " + typeName(scalar));
    return construct(types_.mat(scalar, cols, rows), std::move(args), s->span);
}

const Expr* Checker::construct(const Type* t, std::vector<const Expr*> args, Span span) {
    if (!t->constructible) fail(span, "a value of type " + typeName(t) + " cannot be made");
    if (args.empty()) {
        if (componentCount(t) > kMaxComponents) fail(span, "the value is too large");
        return constExpr(t, zeroValue(t), span);
    }
    if (t->isScalar()) {
        if (args.size() != 1 || !args[0]->type->isScalar()) fail(span, typeName(t) + " cannot be made of " + typeList(args));
        if (args[0]->type == t) return args[0];
        return folded(node(Expr::Kind::Convert, t, span, std::move(args)));
    }
    if (t->isVector()) return constructVector(t, std::move(args), span);
    if (t->isMatrix()) return constructMatrix(t, std::move(args), span);
    const size_t want = t->isArray() ? t->count : t->def->members.size();
    if (args.size() != want) fail(span, typeName(t) + " is made of " + std::to_string(want) + " values, not " + std::to_string(args.size()));
    for (size_t i = 0; i < want; ++i) args[i] = convert(args[i], t->isArray() ? t->element : t->def->members[i].type, t->isArray() ? "the element" : "the member");
    return folded(node(Expr::Kind::Construct, t, span, std::move(args)));
}

const Expr* Checker::constructVector(const Type* t, std::vector<const Expr*> args, Span span) {
    const auto wrong = [&]() { fail(span, typeName(t) + " cannot be made of " + typeList(args)); };
    if (args.size() == 1) {
        const Expr* a = args[0];
        if (a->type->isScalar()) return folded(node(Expr::Kind::Splat, t, span, {convert(a, t->scalar, "the component")}));
        if (!a->type->isVector() || a->type->width() != t->width()) wrong();
        if (conversionRank(a->type, t) >= 0) return convert(a, t, "the vector");
        return folded(node(Expr::Kind::Convert, t, span, {a}));
    }
    int width = 0;
    for (const Expr*& a : args) {
        if (!a->type->isScalar() && !a->type->isVector()) wrong();
        width += a->type->width();
        const Type* part = types_.vec(t->scalar, a->type->width());
        if (conversionRank(a->type, part) < 0) wrong();
        a = convert(a, part, "the component");
    }
    if (width != t->width()) wrong();
    return folded(node(Expr::Kind::Construct, t, span, std::move(args)));
}

const Expr* Checker::constructMatrix(const Type* t, std::vector<const Expr*> args, Span span) {
    const auto wrong = [&]() { fail(span, typeName(t) + " cannot be made of " + typeList(args)); };
    if (args.size() == 1) {
        const Expr* a = args[0];
        if (!a->type->isMatrix() || a->type->cols != t->cols || a->type->rows != t->rows) wrong();
        if (conversionRank(a->type, t) >= 0) return convert(a, t, "the matrix");
        return folded(node(Expr::Kind::Convert, t, span, {a}));
    }
    std::vector<const Expr*> columns;
    const size_t cols = t->cols, rows = t->rows;
    if (args.size() == cols) {
        for (const Expr* a : args) {
            if (conversionRank(a->type, t->element) < 0) wrong();
            columns.push_back(convert(a, t->element, "the column"));
        }
    } else if (args.size() == cols * rows) {
        for (size_t c = 0; c < cols; ++c) {
            std::vector<const Expr*> column;
            for (size_t r = 0; r < rows; ++r) {
                const Expr* a = args[c * rows + r];
                if (!a->type->isScalar() || conversionRank(a->type, t->scalar) < 0) wrong();
                column.push_back(convert(a, t->scalar, "the component"));
            }
            columns.push_back(folded(node(Expr::Kind::Construct, t->element, span, std::move(column))));
        }
    } else {
        wrong();
    }
    return folded(node(Expr::Kind::Construct, t, span, std::move(columns)));
}

} // namespace bro::webgpu::wgsl
