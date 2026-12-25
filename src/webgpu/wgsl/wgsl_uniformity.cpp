// The uniformity analysis. What the specification says with a graph is done
// here by carrying, with every value, what it depends on. Control flow is such
// a value too, and every other one has what it is computed under in it.

#include "webgpu/wgsl/wgsl_uniformity.h"

#include <bitset>
#include <iterator>
#include <map>
#include <set>

namespace bro::webgpu::wgsl {

namespace {

// What a function cannot say of itself: bit 0 is the control flow it is called
// in, and each parameter has a bit for its value and one for what it points to.
constexpr size_t kBits = 512;  // a function has at most 255 parameters
size_t valueBit(int param) { return 1 + 2 * static_cast<size_t>(param); }
size_t contentBit(int param) { return 2 + 2 * static_cast<size_t>(param); }

struct Dep {
    std::bitset<kBits> of;
    bool varies = false;  // whatever the caller gives
    Span cause;           // by this expression

    void join(const Dep& d) {
        of |= d.of;
        if (!varies && d.varies) cause = d.cause;
        varies = varies || d.varies;
    }
    bool operator==(const Dep& d) const { return of == d.of && varies == d.varies; }
};
Dep operator|(Dep a, const Dep& b) {
    a.join(b);
    return a;
}

// What the variables of a function hold, and what its pointers point to there.
using State = std::map<const Var*, Dep>;

void join(State& to, const State& from) {
    for (const auto& [v, d] : from) to[v].join(d);
}

enum class Rule : uint8_t { Derivative, Subgroup, Always };

// Something that has to be uniform, if it is not known to be: the caller sees.
struct Need {
    Rule rule = Rule::Always;
    Span trigger;
    bool isValue = false;  // of a pointer or an operand, not of control flow
    std::bitset<kBits> of;
};

struct Summary {
    std::vector<Need> needs;
    Dep result;
    std::map<int, Dep> contents;  // what each pointer to function memory points to in the end
};

// How a statement can end.
enum : unsigned { kNext = 1, kBreak = 2, kContinue = 4, kReturn = 8 };

class Analysis {
public:
    Analysis(const Module& module, std::vector<Message>& messages) : m_(module), messages_(messages) {}

    bool run() {
        for (const Func* f : m_.functions) function(*f);
        return ok_;
    }

private:
    struct Turn {  // of a loop: what comes to its start
        State state;
        Dep flow;
    };
    struct Exits {  // of what `break` and `continue` leave
        State broken, continued;
        bool isLoop = false;
    };

    // --- functions
    void function(const Func& f) {
        f_ = &f;
        out_ = &summaries_[&f];
        state_.clear();
        lets_.clear();
        turns_.clear();
        exits_.clear();
        Dep flow;
        if (f.stage == ShaderStage::None) {
            flow.of.set(0);
            for (const Var* p : f.params)
                if (isLocal(p)) state_[p].of.set(contentBit(p->index));
        }
        if (block(f.body, flow) & kNext) leave();
        // What a pointer points to is as it was if it is only that.
        for (auto it = out_->contents.begin(); it != out_->contents.end();) {
            Dep same;
            same.of.set(contentBit(it->first));
            it = it->second == same ? out_->contents.erase(it) : std::next(it);
        }
    }

    // A pointer to function memory, or such a variable: its contents are followed.
    static bool isLocal(const Var* v) {
        if (v->kind == Var::Kind::Param) return v->type->isPointer() && v->type->space == AddressSpace::Function;
        return v->kind == Var::Kind::Memory && v->space == AddressSpace::Function;
    }

    void leave() {
        for (const Var* p : f_->params)
            if (isLocal(p)) out_->contents[p->index].join(state_[p]);
    }

    // --- what has to be uniform
    std::string snippet(Span s) const {
        std::string text = m_.source.substr(s.begin, s.end > s.begin ? s.end - s.begin : 0);
        if (const size_t line = text.find('\n'); line != std::string::npos) text = text.substr(0, line) + "...";
        return text.size() > 60 ? text.substr(0, 57) + "..." : text;
    }
    std::string called(Span s) const {
        size_t end = s.begin;
        const auto isName = [&](char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_'; };
        while (end < m_.source.size() && isName(m_.source[end])) ++end;
        return m_.source.substr(s.begin, end - s.begin);
    }

    Severity severity(Rule rule, Span at) const {
        if (rule == Rule::Always) return Severity::Error;
        const std::string_view name = rule == Rule::Derivative ? "derivative_uniformity" : "subgroup_uniformity";
        const ScopedFilter* inner = nullptr;
        for (const ScopedFilter& f : m_.scopedFilters) {
            if (f.filter.rule != name || at.begin < f.over.begin || at.begin >= f.over.end) continue;
            if (!inner || f.over.end - f.over.begin <= inner->over.end - inner->over.begin) inner = &f;
        }
        if (inner) return inner->filter.severity;
        for (const DiagnosticFilter& f : m_.filters)
            if (f.rule == name) return f.severity;
        return Severity::Error;
    }

    void require(const Dep& d, Rule rule, Span trigger, bool isValue) {
        if (d.varies) {
            if (!told_.insert(trigger.begin).second) return;
            const Severity how = severity(rule, trigger);
            if (how == Severity::Off) return;
            const std::string name = "'" + called(trigger) + "'";
            const std::string why = " depends on '" + snippet(d.cause) + "', which can differ between invocations";
            messages_.push_back(m_.locate(trigger, how, isValue ? "what " + name + " is given has to be uniform, and" + why
                                                                : name + " has to be called from uniform control flow, and this" + why));
            ok_ = ok_ && how != Severity::Error;
            return;
        }
        if (d.of.none()) return;
        for (Need& n : out_->needs)
            if (n.trigger.begin == trigger.begin && n.isValue == isValue) {
                n.of |= d.of;
                return;
            }
        out_->needs.push_back({rule, trigger, isValue, d.of});
    }

    static Dep varying(Dep d, Span cause) {
        if (!d.varies) d.cause = cause;
        d.varies = true;
        return d;
    }

    // --- expressions. `flow` is what they are evaluated under.
    static bool isUniform(BuiltinValue b, ShaderStage stage) {
        if (b == BuiltinValue::WorkgroupId || b == BuiltinValue::NumWorkgroups) return true;
        return stage == ShaderStage::Compute && (b == BuiltinValue::SubgroupSize || b == BuiltinValue::NumSubgroups);
    }

    Dep parameter(const Expr& e, const Dep& flow) const {
        const Var& v = *e.var;
        Dep d = flow;
        if (f_->stage == ShaderStage::None) {
            d.of.set(valueBit(v.index));
            return d;
        }
        if (v.type->isStruct() && !v.io.any()) {
            for (const StructMember& m : v.type->def->members)
                if (!isUniform(m.io.builtin, f_->stage)) return varying(d, e.span);
            return d;
        }
        return isUniform(v.io.builtin, f_->stage) ? d : varying(d, e.span);
    }

    // What the place itself depends on: the pointers and the indices to it.
    Dep address(const Expr& e, const Dep& flow) {
        switch (e.kind) {
            case Expr::Kind::Var:
                if (e.var->kind == Var::Kind::Let) return lets_[e.var] | flow;
                if (e.var->kind == Var::Kind::Param) return parameter(e, flow);
                return flow;
            case Expr::Kind::Index: return address(*e.args[0], flow) | expr(*e.args[1], flow);
            case Expr::Kind::AddressOf:
            case Expr::Kind::Deref:
            case Expr::Kind::Member: return address(*e.args[0], flow);
            default: return expr(e, flow);
        }
    }

    // What is at a place, `at` being its address and `e` a pointer or a reference.
    Dep contents(const Expr& e, const Dep& at) {
        const Var* root = rootOf(&e);
        if (root && isLocal(root)) return at | state_[root];
        const bool fixed = e.type->space == AddressSpace::Uniform || (e.type->space == AddressSpace::Storage && e.type->access == Access::Read);
        return fixed ? at : varying(at, e.span);
    }

    Dep expr(const Expr& e, const Dep& flow) {
        switch (e.kind) {
            case Expr::Kind::Const: return flow;
            case Expr::Kind::Var:
                if (e.var->kind == Var::Kind::Let) return lets_[e.var] | flow;
                if (e.var->kind == Var::Kind::Param && !e.type->isHandle()) return parameter(e, flow);
                return flow;
            case Expr::Kind::Load: return contents(*e.args[0], address(*e.args[0], flow));
            case Expr::Kind::AddressOf:
            case Expr::Kind::Deref: return address(e, flow);
            case Expr::Kind::Member: {
                // The members of an entry point's structure are inputs, each on its own.
                const Expr& of = *e.args[0];
                if (of.kind == Expr::Kind::Var && of.var->kind == Var::Kind::Param && f_->stage != ShaderStage::None && of.type->isStruct()) {
                    const StructMember& m = of.type->def->members[static_cast<size_t>(e.member)];
                    return isUniform(m.io.builtin, f_->stage) ? flow : varying(flow, e.span);
                }
                return expr(of, flow);
            }
            case Expr::Kind::Binary:
                if (e.op == Op::LogAnd || e.op == Op::LogOr) return expr(*e.args[1], expr(*e.args[0], flow));
                break;
            case Expr::Kind::Call: return call(e, flow);
            case Expr::Kind::Builtin: return builtin(e, flow);
            default: break;
        }
        return all(e, flow);
    }

    Dep all(const Expr& e, const Dep& flow) {
        Dep d = flow;
        for (const Expr* a : e.args) d.join(expr(*a, flow));
        return d;
    }

    Dep builtin(const Expr& e, const Dep& flow) {
        const Fn fn = e.fn;
        if ((fn >= Fn::Dpdx && fn <= Fn::FwidthFine) || fn == Fn::TextureSample || fn == Fn::TextureSampleBias || fn == Fn::TextureSampleCompare) {
            const Dep d = all(e, flow);
            require(flow, Rule::Derivative, e.span, false);
            return varying(d, e.span);
        }
        if (fn == Fn::StorageBarrier || fn == Fn::TextureBarrier || fn == Fn::WorkgroupBarrier) {
            require(flow, Rule::Always, e.span, false);
            return flow;
        }
        if (fn == Fn::WorkgroupUniformLoad) {
            const Dep at = address(*e.args[0], flow);
            require(flow, Rule::Always, e.span, false);
            require(at, Rule::Always, e.span, true);
            return flow;
        }
        if (fn == Fn::ArrayLength) return address(*e.args[0], flow);
        if (fn >= Fn::AtomicLoad && fn <= Fn::AtomicCompareExchangeWeak) return varying(all(e, flow), e.span);
        if (fn >= Fn::SubgroupAdd) {
            const Dep d = all(e, flow);
            require(flow, Rule::Subgroup, e.span, false);
            if (fn == Fn::SubgroupShuffleUp || fn == Fn::SubgroupShuffleDown || fn == Fn::SubgroupShuffleXor)
                require(expr(*e.args[1], flow), Rule::Subgroup, e.span, true);
            return varying(d, e.span);
        }
        const Dep d = all(e, flow);
        if (fn != Fn::TextureLoad) return d;
        const Type* t = e.args[static_cast<size_t>(e.texture.texture)]->type;
        return t->texture == TextureKind::Storage && t->access == Access::ReadWrite ? varying(d, e.span) : d;
    }

    // Whether a pointer or a reference is to all of its variable.
    static bool isWhole(const Expr& e) {
        const Expr* at = &e;
        for (;;) {
            if (at->kind == Expr::Kind::AddressOf || at->kind == Expr::Kind::Deref) at = at->args[0];
            else if (at->kind == Expr::Kind::Var && at->var->kind == Var::Kind::Let) at = at->var->init;
            else return at->kind == Expr::Kind::Var;
        }
    }

    void write(const Expr& to, const Dep& at, const Dep& value) {
        const Var* root = rootOf(&to);
        if (!root || !isLocal(root)) return;
        Dep& held = state_[root];
        if (isWhole(to)) held = value;
        else held.join(at | value);
    }

    Dep call(const Expr& e, const Dep& flow) {
        const Summary& f = summaries_[e.func];
        std::vector<Dep> values;
        std::vector<Dep> held(e.args.size());
        for (const Expr* a : e.args) values.push_back(expr(*a, flow));
        for (size_t i = 0; i < e.args.size(); ++i)
            if (e.args[i]->type->isPointer()) held[i] = contents(*e.args[i], values[i]);
        const auto here = [&](const std::bitset<kBits>& of) {
            Dep d;
            if (of[0]) d.join(flow);
            for (size_t i = 0; i < values.size(); ++i) {
                if (of[valueBit(static_cast<int>(i))]) d.join(values[i]);
                if (of[contentBit(static_cast<int>(i))]) d.join(held[i]);
            }
            return d;
        };
        const auto given = [&](const Dep& d) {
            Dep r = here(d.of) | flow;
            return d.varies ? varying(r, e.span) : r;
        };
        // Told of where the function is that needs it, whoever calls it.
        for (const Need& n : f.needs) require(here(n.of), n.rule, n.trigger, n.isValue);
        for (const auto& [i, d] : f.contents) write(*e.args[static_cast<size_t>(i)], values[static_cast<size_t>(i)], given(d));
        return given(f.result);
    }

    // --- statements. `flow` becomes what comes after them is under.
    unsigned block(const Block& b, Dep& flow) {
        unsigned ends = kNext;
        for (const Stmt* s : b) {
            if (!(ends & kNext)) break;
            ends = (ends & ~kNext) | stmt(*s, flow);
        }
        return ends;
    }

    unsigned stmt(const Stmt& s, Dep& flow) {
        switch (s.kind) {
            case Stmt::Kind::Block: {
                Dep inside = flow;
                const unsigned ends = block(s.body, inside);
                if (ends != kNext) flow = inside;
                return ends;
            }
            case Stmt::Kind::Declare: {
                const Dep d = s.var->init ? expr(*s.var->init, flow) : flow;
                (s.var->kind == Var::Kind::Let ? lets_ : state_)[s.var] = d;
                return kNext;
            }
            case Stmt::Kind::Assign: {
                const Dep at = address(*s.target, flow);
                Dep value;
                if (s.op != Op::None) value = contents(*s.target, at);
                value.join(expr(*s.expr, flow));
                write(*s.target, at, value);
                return kNext;
            }
            case Stmt::Kind::Evaluate:
                if (s.expr->type->isReference()) address(*s.expr, flow);
                else expr(*s.expr, flow);
                return kNext;
            case Stmt::Kind::If: return branches(s, flow);
            case Stmt::Kind::Switch: return branches(s, flow);
            case Stmt::Kind::Loop: return loop(s, flow);
            case Stmt::Kind::Break: join(exits_.back().broken, state_); return kBreak;
            case Stmt::Kind::Continue: {
                size_t i = exits_.size() - 1;
                while (!exits_[i].isLoop) --i;
                join(exits_[i].continued, state_);
                return kContinue;
            }
            case Stmt::Kind::Return:
                if (s.expr) out_->result.join(expr(*s.expr, flow));
                leave();
                return kReturn;
            case Stmt::Kind::Discard: return kNext;  // the invocation goes on as a helper
        }
        return kNext;
    }

    // One of several blocks. What is after them is as uniform as what is before
    // if every one of them comes there.
    unsigned branches(const Stmt& s, Dep& flow) {
        const Dep chosen = expr(*s.expr, flow);
        const State before = state_;
        State after;
        Dep together;
        unsigned ends = 0;
        const auto branch = [&](const Block& b) {
            state_ = before;
            Dep inside = chosen;
            const unsigned how = block(b, inside);
            if (how & kNext) join(after, state_);
            together.join(inside);
            ends |= how;
        };
        if (s.kind == Stmt::Kind::If) {
            branch(s.body);
            branch(s.other);
        } else {
            exits_.push_back({});
            for (const SwitchCase& c : s.cases) branch(c.body);
            join(after, exits_.back().broken);
            exits_.pop_back();
            if (ends & kBreak) ends = (ends & ~kBreak) | kNext;
        }
        state_ = std::move(after);
        if (ends != kNext) flow = together;
        return ends;
    }

    // Gone round until what comes back to the start is nothing new. It is kept
    // for when a loop around this one brings it here again.
    unsigned loop(const Stmt& s, Dep& flow) {
        {
            Turn& start = turns_[&s];
            join(start.state, state_);
            start.flow.join(flow);
        }
        for (;;) {
            const Turn start = turns_[&s];
            state_ = start.state;
            Dep inside = start.flow;
            exits_.push_back({{}, {}, true});
            unsigned ends = 0;
            if (s.expr) {
                inside = expr(*s.expr, inside);
                join(exits_.back().broken, state_);
                ends |= kBreak;
            }
            const unsigned body = block(s.body, inside);
            ends |= body;
            if (body & kNext) join(exits_.back().continued, state_);
            if (body & (kNext | kContinue)) {
                state_ = exits_.back().continued;
                block(s.continuing, inside);
                if (s.breakIf) {
                    inside = expr(*s.breakIf, inside);
                    join(exits_.back().broken, state_);
                    ends |= kBreak;
                }
                Turn& next = turns_[&s];
                join(next.state, state_);
                next.flow.join(inside);
            }
            State broken = std::move(exits_.back().broken);
            exits_.pop_back();
            const Turn& next = turns_[&s];
            if (!(next.flow == start.flow) || next.state != start.state) continue;

            state_ = std::move(broken);
            ends = (ends & kReturn) | (ends & kBreak ? kNext : 0u);
            if (ends != kNext) flow = start.flow | inside;
            return ends;
        }
    }

    const Module& m_;
    std::vector<Message>& messages_;
    std::map<const Func*, Summary> summaries_;
    std::set<uint32_t> told_;
    bool ok_ = true;

    // Of the function that is read.
    const Func* f_ = nullptr;
    Summary* out_ = nullptr;
    State state_;
    State lets_;
    std::map<const Stmt*, Turn> turns_;
    std::vector<Exits> exits_;
};

} // namespace

bool checkUniformity(const Module& module, std::vector<Message>& messages) { return Analysis(module, messages).run(); }

} // namespace bro::webgpu::wgsl
