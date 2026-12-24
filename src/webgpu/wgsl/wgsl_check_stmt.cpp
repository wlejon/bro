// Statements: checked, made simpler, and followed to see where they can end.

#include "webgpu/wgsl/wgsl_builtins.h"
#include "webgpu/wgsl/wgsl_checker.h"

#include <algorithm>

namespace bro::webgpu::wgsl {

namespace {
std::string quoted(std::string_view s) { return "'" + std::string(s) + "'"; }
} // namespace

Stmt& Checker::add(Block& out, Stmt::Kind kind, Span span) {
    Stmt& s = out_.stmts.emplace_back();
    s.kind = kind;
    s.span = span;
    out.push_back(&s);
    return s;
}

unsigned Checker::block(const SynBlock& in, Block& out) {
    fn_->scopes.emplace_back();
    const unsigned ends = statements(in, out);
    fn_->scopes.pop_back();
    return ends;
}

// What follows a statement that never goes on is checked, and dropped.
unsigned Checker::statements(const SynBlock& in, Block& out) {
    unsigned ends = kNext;
    Block dropped;
    bool warned = false;
    for (const SynStmt* s : in) {
        const bool reached = ends & kNext;
        if (!reached && !warned && s->kind != SynStmt::Kind::ConstAssert) {
            warn(s->span, "this code is never reached");
            warned = true;
        }
        const unsigned its = statement(*s, reached ? out : dropped);
        if (reached) ends = (ends & ~static_cast<unsigned>(kNext)) | its;
    }
    return ends;
}

unsigned Checker::statement(const SynStmt& s, Block& out) {
    Deeper deeper(*this, s.span);
    switch (s.kind) {
        case SynStmt::Kind::Block: {
            Stmt& b = add(out, Stmt::Kind::Block, s.span);
            return block(s.body, b.body);
        }
        case SynStmt::Kind::Var:
        case SynStmt::Kind::Let:
        case SynStmt::Kind::Const: declarationStatement(s, out); return kNext;
        case SynStmt::Kind::ConstAssert: constAssert(s.expr); return kNext;
        case SynStmt::Kind::Assign: assignment(s, out); return kNext;
        case SynStmt::Kind::Phony: {
            const Expr* e = concrete(value(s.expr));
            const Type* t = e->type;
            if (!t->constructible && !t->isPointer() && !t->isHandle()) fail(s.span, "a " + typeName(t) + " cannot be assigned");
            // A constant or a handle has nothing to do.
            if (!e->isConst() && !t->isHandle()) add(out, Stmt::Kind::Evaluate, s.span).expr = e;
            return kNext;
        }
        case SynStmt::Kind::Call: callStatement(s, out); return kNext;
        case SynStmt::Kind::If: {
            Stmt& i = add(out, Stmt::Kind::If, s.span);
            i.expr = condition(s.expr, "an if's condition");
            const unsigned a = block(s.body, i.body);
            return a | block(s.other, i.other);
        }
        case SynStmt::Kind::Switch: return switchStatement(s, out);
        case SynStmt::Kind::Loop:
        case SynStmt::Kind::For:
        case SynStmt::Kind::While: return loopStatement(s, out);
        case SynStmt::Kind::Break: jump(s); add(out, Stmt::Kind::Break, s.span); return kBreak;
        case SynStmt::Kind::Continue: {
            jump(s);
            Jump* loop = nearestLoop();
            loop->continueAt = std::min(loop->continueAt, fn_->order);
            add(out, Stmt::Kind::Continue, s.span);
            return kContinue;
        }
        case SynStmt::Kind::Return: return returnStatement(s, out);
        case SynStmt::Kind::Discard:
            limit(kFragment, "'discard'", s.span);
            fn_->discards = true;
            add(out, Stmt::Kind::Discard, s.span);
            return kNext;
        case SynStmt::Kind::BreakIf: break;
    }
    fail(s.span, "'break if' can only end a continuing block");
}

void Checker::declarationStatement(const SynStmt& s, Block& out) {
    const Type* declared = s.type ? type(s.type) : nullptr;
    const Expr* init = s.expr ? value(s.expr) : nullptr;
    if (init && declared) init = convert(init, declared, "the initial value");

    if (s.kind == SynStmt::Kind::Const) {
        if (!init->isConst()) fail(init->span, "the value of a const has to be a constant");
        declareLocal(s.name, s.nameSpan, {init, nullptr});
        return;
    }
    if (init) init = concrete(init);
    if (s.kind == SynStmt::Kind::Let) {
        if (init->type->isHandle()) {
            declareLocal(s.name, s.nameSpan, {init, nullptr});
            return;
        }
        if (!init->type->constructible && !init->type->isPointer()) fail(s.span, "a let cannot hold a " + typeName(init->type));
        Var& v = makeVar(s.name, Var::Kind::Let, init->type, s.nameSpan);
        v.init = init;
        declareLocal(s.name, s.nameSpan, {nullptr, &v});
        add(out, Stmt::Kind::Declare, s.span).var = &v;
        return;
    }
    if (!s.qualifiers.empty()) {
        if (s.qualifiers.size() != 1) fail(s.span, "a variable in a function has no access mode");
        if (enumerant(s.qualifiers[0], "an address space") != "function") fail(s.qualifiers[0]->span, "a variable in a function is in the function address space");
    }
    const Type* t = declared ? declared : init ? init->type : nullptr;
    if (!t) fail(s.span, quoted(s.name) + " needs a type or an initial value");
    if (!t->constructible) fail(s.span, "a variable in a function cannot hold a " + typeName(t));
    Var& v = makeVar(s.name, Var::Kind::Memory, t, s.nameSpan);
    v.space = AddressSpace::Function;
    v.reference = types_.reference(v.space, t, v.access);
    v.init = init;
    declareLocal(s.name, s.nameSpan, {nullptr, &v});
    add(out, Stmt::Kind::Declare, s.span).var = &v;
}

void Checker::assignment(const SynStmt& s, Block& out) {
    const Expr* target = expr(s.target);
    if (!target->type->isReference()) fail(target->span, "this cannot be assigned to: it is a value, not a place in memory");
    const Type* t = target->type->element;
    if (target->type->access == Access::Read) fail(target->span, "this memory can only be read");
    if (!t->constructible) fail(target->span, t->kind == TypeKind::Atomic ? "an atomic is written by atomicStore" : "a " + typeName(t) + " cannot be assigned");
    const Expr* v = nullptr;
    if (s.step) {
        if (t->kind != TypeKind::I32 && t->kind != TypeKind::U32) fail(s.span, "'++' and '--' take an i32 or a u32, not " + typeName(t));
        v = constInt(t, 1, s.span);
        loaded(target);
    } else {
        v = value(s.expr);
        if (s.op == Op::None) {
            v = convert(v, t, "what is assigned");
        } else {
            const Expr* now = loaded(target);
            const Type* made = operands(s.op, now, v, s.span);
            if (made != t) fail(s.span, "this gives " + typeName(made) + ", which cannot be assigned to " + typeName(t));
        }
    }
    if (const Var* root = rootOf(target)) fn_->writes.insert(root);
    Stmt& a = add(out, Stmt::Kind::Assign, s.span);
    a.op = s.op;
    a.target = target;
    a.expr = v;
}

void Checker::callStatement(const SynStmt& s, Block& out) {
    const Expr* e = expr(s.expr);
    const std::string_view name = s.expr->args[0]->text;
    const Decl* d = global(name);
    const bool isFunction = d ? d->func != nullptr : isBuiltinFunction(name);
    if (!isFunction) fail(s.span, "a value is made here and not used");
    const bool wanted = d ? d->func->mustUse : e->type->kind != TypeKind::Void && (e->kind != Expr::Kind::Builtin || mustUse(e->fn));
    if (wanted) fail(s.span, "the result of " + quoted(name) + " has to be used");
    add(out, Stmt::Kind::Evaluate, s.span).expr = e;
}

unsigned Checker::switchStatement(const SynStmt& s, Block& out) {
    const Expr* on = value(s.expr);
    const Type* t = on->type;
    std::vector<std::vector<const Expr*>> selectors;
    for (const SynCase& c : s.cases) {
        std::vector<const Expr*>& own = selectors.emplace_back();
        for (const Syn* selector : c.selectors) {
            if (!selector) {
                own.push_back(nullptr);
                continue;
            }
            const Expr* e = value(selector);
            if (!e->isConst()) fail(e->span, "a case's value has to be a constant");
            t = commonScalar(t, e->type);
            if (!t) fail(e->span, "a case is of the switch's type, not " + typeName(e->type));
            own.push_back(e);
        }
    }
    t = types_.concrete(t);
    if (!t->isInteger()) fail(on->span, "a switch is on an i32 or a u32, not " + typeName(t));

    Stmt& made = add(out, Stmt::Kind::Switch, s.span);
    made.expr = convert(on, t, "the switch's value");
    std::set<int64_t> seen;
    bool hasDefault = false;
    unsigned ends = 0;
    fn_->jumps.push_back({});
    for (size_t i = 0; i < s.cases.size(); ++i) {
        SwitchCase c;
        for (const Expr* e : selectors[i]) {
            if (!e) {
                if (hasDefault) fail(s.cases[i].span, "a switch has one default");
                hasDefault = c.isDefault = true;
                continue;
            }
            const Expr* v = convert(e, t, "a case's value");
            if (!seen.insert(v->value[0].i).second) fail(v->span, "the value " + std::to_string(v->value[0].i) + " has a case already");
            c.selectors.push_back(v->value[0]);
        }
        ends |= block(s.cases[i].body, c.body);
        made.cases.push_back(std::move(c));
    }
    fn_->jumps.pop_back();
    if (!hasDefault) fail(s.span, "a switch needs a default");
    if (ends & kBreak) ends = (ends & ~static_cast<unsigned>(kBreak)) | kNext;
    return ends;
}

unsigned Checker::loopStatement(const SynStmt& s, Block& out) {
    // Around a for's own variable there is a scope, and a block.
    Block* into = &out;
    fn_->scopes.emplace_back();
    if (s.init) {
        into = &add(out, Stmt::Kind::Block, s.span).body;
        statement(*s.init, *into);
    }
    Stmt& loop = add(*into, Stmt::Kind::Loop, s.span);
    if (s.expr) loop.expr = condition(s.expr, "a loop's condition");
    unsigned ends = s.expr ? kBreak : 0u;

    Jump own;
    own.isLoop = true;
    fn_->jumps.push_back(own);
    // The continuing block sees what the body declares; a for's third part does not.
    fn_->scopes.emplace_back();
    ends |= statements(s.body, loop.body);
    if (s.update) {
        fn_->scopes.pop_back();
        fn_->scopes.emplace_back();
    }
    fn_->jumps.back().inContinuing = true;
    fn_->jumps.back().continuingAt = fn_->order;
    if (s.update) {
        statement(*s.update, loop.continuing);
    } else if (s.hasContinuing) {
        fn_->scopes.emplace_back();
        SynBlock rest = s.continuing;
        const SynStmt* last = !rest.empty() && rest.back()->kind == SynStmt::Kind::BreakIf ? rest.back() : nullptr;
        if (last) rest.pop_back();
        ends |= statements(rest, loop.continuing);
        if (last) {
            loop.breakIf = condition(last->expr, "a 'break if'");
            ends |= kBreak;
        }
        fn_->scopes.pop_back();
    }
    fn_->scopes.pop_back();
    fn_->jumps.pop_back();
    fn_->scopes.pop_back();

    ends = (ends & kReturn) | (ends & kBreak ? static_cast<unsigned>(kNext) : 0u);
    if (!ends) fail(s.span, "the loop never ends");
    return ends;
}

Checker::Jump* Checker::nearestLoop() {
    for (auto j = fn_->jumps.rbegin(); j != fn_->jumps.rend(); ++j)
        if (j->isLoop) return &*j;
    return nullptr;
}

void Checker::jump(const SynStmt& s) const {
    const bool isBreak = s.kind == SynStmt::Kind::Break;
    const char* const what = isBreak ? "'break'" : "'continue'";
    for (auto j = fn_->jumps.rbegin(); j != fn_->jumps.rend(); ++j) {
        if (!j->isLoop && !isBreak) continue;
        if (j->inContinuing) fail(s.span, std::string(what) + " cannot leave a continuing block");
        return;
    }
    fail(s.span, std::string(what) + (isBreak ? " is not in a loop or a switch" : " is not in a loop"));
}

unsigned Checker::returnStatement(const SynStmt& s, Block& out) {
    for (const Jump& j : fn_->jumps)
        if (j.inContinuing) fail(s.span, "'return' cannot leave a continuing block");
    const Type* wanted = fn_->func->result;
    const bool isVoid = wanted->kind == TypeKind::Void;
    if (!s.expr && !isVoid) fail(s.span, quoted(fn_->func->name) + " returns a " + typeName(wanted));
    if (s.expr && isVoid) fail(s.span, quoted(fn_->func->name) + " returns nothing");
    const Expr* e = s.expr ? convert(value(s.expr), wanted, "what is returned") : nullptr;
    add(out, Stmt::Kind::Return, s.span).expr = e;
    return kReturn;
}

} // namespace bro::webgpu::wgsl
