// What is asked of a shader's types and tree, and the way in: essl::parse.

#include "webgl/essl/essl_parser.h"

#include <algorithm>
#include <unordered_set>

namespace bro::webgl::essl {

std::string typeName(const Type& t) {
    std::string s;
    switch (t.basic) {
        case Basic::Void: s = "void"; break;
        case Basic::Struct: s = t.def->name.empty() ? "structure" : t.def->name; break;
        case Basic::Sampler:
            s = t.sampled == Basic::Int ? "isampler" : t.sampled == Basic::Uint ? "usampler" : "sampler";
            s += t.dim == Dim::D2 ? "2D" : t.dim == Dim::D3 ? "3D" : t.dim == Dim::Cube ? "Cube" : "2DArray";
            if (t.shadow) s += "Shadow";
            break;
        default:
            if (t.cols > 1) {
                s = "mat" + std::to_string(t.cols);
                if (t.cols != t.rows) s += "x" + std::to_string(t.rows);
            } else if (t.rows > 1) {
                s = (t.basic == Basic::Int ? "ivec" : t.basic == Basic::Uint ? "uvec" : t.basic == Basic::Bool ? "bvec" : "vec") + std::to_string(t.rows);
            } else {
                s = t.basic == Basic::Int ? "int" : t.basic == Basic::Uint ? "uint" : t.basic == Basic::Bool ? "bool" : "float";
            }
    }
    if (t.array > 0) s += "[" + std::to_string(t.array) + "]";
    if (t.array < 0) s += "[]";
    return s;
}

uint64_t componentCount(const Type& t) {
    uint64_t n = static_cast<uint64_t>(t.cols) * t.rows;
    if (t.basic == Basic::Struct) {
        n = 0;
        for (const Field& f : t.def->fields) n = std::min<uint64_t>(n + componentCount(f.type), uint64_t{1} << 40);
    }
    return std::min<uint64_t>(n * static_cast<uint64_t>(std::max(t.array, 1)), uint64_t{1} << 40);
}

bool sameType(const Type& a, const Type& b) {
    if (a.basic != Basic::Struct || a.def == b.def) return a == b;
    if (b.basic != Basic::Struct || a.array != b.array || a.def->name != b.def->name || a.def->fields.size() != b.def->fields.size()) return false;
    for (size_t k = 0; k < a.def->fields.size(); ++k) {
        const Field &x = a.def->fields[k], &y = b.def->fields[k];
        if (x.name != y.name || x.rowMajor != y.rowMajor || !sameType(x.type, y.type)) return false;
    }
    return true;
}

bool contains(const Type& t, Basic b) {
    if (t.basic != Basic::Struct) return t.basic == b;
    return b == Basic::Struct || std::any_of(t.def->fields.begin(), t.def->fields.end(), [b](const Field& f) { return contains(f.type, b); });
}

bool partOf(const Expr& e, const Var*& var, Path& path) {
    if (e.kind == Expr::Kind::Var) {
        var = e.var;
        path.clear();
        return true;
    }
    if (e.kind != Expr::Kind::Member && e.kind != Expr::Kind::Index && e.kind != Expr::Kind::Swizzle) return false;
    if (!partOf(*e.args[0], var, path)) return false;
    // A path goes no deeper than a vector or a matrix: it is used whole.
    if (e.kind == Expr::Kind::Member) path.push_back(e.member);
    else if (e.kind == Expr::Kind::Index && e.args[0]->type.isArray())
        path.push_back(e.args[1]->kind == Expr::Kind::Const ? e.args[1]->value[0].i : -1);
    return true;
}

bool Uses::part(const Var* v, const Path& path) const {
    const auto it = of.find(v);
    if (it == of.end()) return false;
    return std::any_of(it->second.begin(), it->second.end(), [&](const Path& used) {
        for (size_t k = 0; k < std::min(used.size(), path.size()); ++k)
            if (used[k] >= 0 && path[k] >= 0 && used[k] != path[k]) return false;
        return true;
    });
}

namespace {

struct UseFinder {
    Uses out;
    std::unordered_set<const Func*> seen;

    void expr(const Expr* e) {
        if (!e) return;
        const Var* v = nullptr;
        Path path;
        if (partOf(*e, v, path)) {
            auto& paths = out.of[v];
            if (std::find(paths.begin(), paths.end(), path) == paths.end()) paths.push_back(path);
            // The indices on the way are read as well.
            for (const Expr* p = e; p->kind != Expr::Kind::Var; p = p->args[0])
                if (p->kind == Expr::Kind::Index) expr(p->args[1]);
            return;
        }
        for (const Expr* a : e->args) expr(a);
        if (e->func) func(e->func);
    }
    void stmts(const std::vector<const Stmt*>& of) {
        for (const Stmt* s : of) {
            expr(s->expr);
            expr(s->step);
            stmts(s->body);
            stmts(s->other);
        }
    }
    void func(const Func* f) {
        if (seen.insert(f).second) stmts(f->body);
    }
};

} // namespace

Uses usesOf(const Shader& shader) {
    UseFinder f;
    f.func(shader.main);
    // A global's start is worked out only if the global is used, which another's
    // start may be the one to do: later ones can only use earlier ones.
    for (auto g = shader.globals.rbegin(); g != shader.globals.rend(); ++g)
        if ((*g)->init && !(*g)->isConst && f.out.any(*g)) f.expr((*g)->init);
    return std::move(f.out);
}

std::unique_ptr<Shader> parse(std::string_view source, Stage stage, const Limits& limits, std::string& log) {
    try {
        auto shader = std::make_unique<Shader>();
        Preprocessed text;
        preprocess(source, stage, limits, text);
        Parser(text, stage, limits, *shader).run();
        return shader;
    } catch (const CompileError& e) {
        log += "ERROR: 0:" + std::to_string(e.line) + ": '" + e.token + "' : " + e.message + "\n";
        return nullptr;
    }
}

} // namespace bro::webgl::essl
