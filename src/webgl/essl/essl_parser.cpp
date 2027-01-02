// Declarations and statements of GLSL ES 1.00 and 3.00.

#include "webgl/essl/essl_parser.h"
#include "webgl/essl/essl_builtins.h"

#include <algorithm>
#include <unordered_set>

namespace bro::webgl::essl {

namespace {

constexpr int kMaxDepth = 300;             // of the parser in itself
constexpr uint64_t kMaxComponents = 1u << 22;  // in one variable: 16 MiB
constexpr int kMaxStructNesting = 8;

// Words kept for later versions: no name of a program's. (Those that other
// languages of the family have and these do not, `sampler` or `buffer`, are
// ordinary names.)
bool isReserved(std::string_view s, Dialect dialect) {
    static const std::unordered_set<std::string_view> kBoth = {
        "asm", "class", "union", "enum", "typedef", "template", "this", "goto", "inline", "noinline", "volatile", "public",
        "static", "extern", "external", "interface", "long", "short", "double", "half", "fixed", "unsigned", "superp",
        "input", "output", "hvec2", "hvec3", "hvec4", "dvec2", "dvec3", "dvec4", "fvec2", "fvec3", "fvec4", "sizeof",
        "cast", "namespace", "using", "sampler3DRect", "sampler1D", "sampler1DShadow", "sampler2DRect", "sampler2DRectShadow"};
    static const std::unordered_set<std::string_view> k300 = {
        "attribute", "varying", "coherent", "restrict", "readonly", "writeonly", "resource", "atomic_uint", "noperspective",
        "patch", "sample", "subroutine", "common", "partition", "active", "filter", "sampler1DArray", "sampler1DArrayShadow",
        "samplerBuffer", "sampler2DMS", "sampler2DMSArray", "image1D", "image2D", "image3D", "imageCube", "image1DArray",
        "image2DArray", "imageBuffer"};
    static const std::unordered_set<std::string_view> k100 = {"packed", "switch", "default", "flat", "sampler3D", "sampler2DShadow"};
    static const std::unordered_set<std::string_view> kKeywords = {
        "const", "uniform", "in", "out", "inout", "if", "else", "for", "while", "do", "break", "continue", "return", "discard",
        "struct", "void", "true", "false", "highp", "mediump", "lowp", "precision", "invariant"};
    static const std::unordered_set<std::string_view> kKeywords300 = {"layout", "centroid", "flat", "smooth", "case", "default", "switch"};
    static const std::unordered_set<std::string_view> kKeywords100 = {"attribute", "varying"};
    return kBoth.count(s) || kKeywords.count(s) ||
           (dialect == Dialect::Es300 ? k300.count(s) || kKeywords300.count(s) : k100.count(s) || kKeywords100.count(s));
}

} // namespace

Parser::Deeper::Deeper(Parser& parser) : p(parser) {
    if (++p.depth_ > kMaxDepth) p.fail("the shader is nested too deeply");
}

Parser::Parser(const Preprocessed& in, Stage stage, const Limits& limits, Shader& out)
    : in_(in), stage_(stage), dialect_(in.dialect), limits_(limits), out_(out) {
    out_.stage = stage;
    out_.dialect = in.dialect;
    scopes_.emplace_back();
    builtins();
    // The program's own names are in a scope inside the language's.
    scopes_.emplace_back();
}

void Parser::fail(int line, std::string_view token, const std::string& message) {
    throw CompileError{line, std::string(token), message};
}
void Parser::fail(const std::string& message) const {
    fail(now().line, now().kind == Token::Kind::End ? "end of source" : now().text, message);
}

bool Parser::eat(std::string_view s) {
    if (!is(s)) return false;
    ++at_;
    return true;
}
void Parser::need(std::string_view s) {
    if (!eat(s)) fail("syntax error, '" + std::string(s) + "' is expected");
}
std::string Parser::name(const char* what) {
    if (now().kind != Token::Kind::Name) fail(std::string("syntax error, ") + what + " is expected");
    checkName(std::string(now().text), now().line);
    return std::string(in_.tokens[at_++].text);
}

// --- names -----------------------------------------------------------------

void Parser::checkName(const std::string& n, int line) const {
    if (n.rfind("gl_", 0) == 0) fail(line, n, "names that start with 'gl_' are the language's");
    if (n.rfind("webgl_", 0) == 0 || n.rfind("_webgl_", 0) == 0) fail(line, n, "names that start with 'webgl_' are reserved");
    if (n.size() > 1024) fail(line, n.substr(0, 40) + "...", "the name is longer than 1024 characters");
    Type t;
    if (isReserved(n, dialect_) || builtinType(n, t)) fail(line, n, "is a reserved word");
}

const Parser::Named* Parser::find(std::string_view n) const {
    const std::string key(n);
    for (auto s = scopes_.rbegin(); s != scopes_.rend(); ++s)
        if (const auto it = s->find(key); it != s->end()) return &it->second;
    return nullptr;
}

void Parser::declare(const std::string& n, Named what, int line) {
    if (!scopes_.back().emplace(n, what).second) fail(line, n, "redefinition");
}

Var* Parser::makeVar(std::string n, Type type, Storage storage, int line) {
    if (componentCount(type) > kMaxComponents) fail(line, n, "is too large");
    Var& v = out_.vars.emplace_back();
    v.name = std::move(n);
    v.type = type;
    v.storage = storage;
    v.line = line;
    return &v;
}

Var* Parser::builtin(const char* n, Type type, BuiltInVar which, bool readOnly) {
    Var* v = makeVar(n, type, Storage::BuiltIn, 0);
    v->builtin = which;
    v->readOnly = readOnly;
    scopes_.back()[n].var = v;
    return v;
}

void Parser::builtins() {
    const bool es3 = dialect_ == Dialect::Es300;
    const int drawBuffers = es3 || (limits_.extensions & kDrawBuffers) ? limits_.maxDrawBuffers : 1;
    const Type f = vec(Basic::Float, 1), i = vec(Basic::Int, 1);
    if (stage_ == Stage::Vertex) {
        builtin("gl_Position", vec(Basic::Float, 4), BuiltInVar::Position, false);
        builtin("gl_PointSize", f, BuiltInVar::PointSize, false);
        for (const char* n : {"gl_Position", "gl_PointSize"}) const_cast<Var*>(scopes_.back()[n].var)->invariant = in_.invariantAll;
        if (es3) {
            builtin("gl_VertexID", i, BuiltInVar::VertexID, true);
            builtin("gl_InstanceID", i, BuiltInVar::InstanceID, true);
        }
    } else {
        builtin("gl_FragCoord", vec(Basic::Float, 4), BuiltInVar::FragCoord, true);
        builtin("gl_FrontFacing", vec(Basic::Bool, 1), BuiltInVar::FrontFacing, true);
        builtin("gl_PointCoord", vec(Basic::Float, 2), BuiltInVar::PointCoord, true);
        if (es3 || (in_.asked & kFragDepth)) builtin(es3 ? "gl_FragDepth" : "gl_FragDepthEXT", f, BuiltInVar::FragDepth, false);
        if (!es3) {
            if (in_.asked & kDrawBuffers) out_.fragColorOutputs = drawBuffers;
            builtin("gl_FragColor", vec(Basic::Float, 4), BuiltInVar::FragColor, false);
            builtin("gl_FragData", vec(Basic::Float, 4).arrayOf(drawBuffers), BuiltInVar::FragData, false);
        }
    }
    const auto constant = [&](const char* n, int value) {
        Var* v = makeVar(n, i, Storage::Global, 0);
        v->isConst = v->readOnly = true;
        Scalar s;
        s.i = value;
        v->value = {s};
        scopes_.back()[n].var = v;
    };
    constant("gl_MaxVertexAttribs", limits_.maxVertexAttribs);
    constant("gl_MaxVertexUniformVectors", limits_.maxVertexUniformVectors);
    constant("gl_MaxFragmentUniformVectors", limits_.maxFragmentUniformVectors);
    constant("gl_MaxVertexTextureImageUnits", limits_.maxVertexTextureUnits);
    constant("gl_MaxTextureImageUnits", limits_.maxTextureUnits);
    constant("gl_MaxCombinedTextureImageUnits", limits_.maxCombinedTextureUnits);
    constant("gl_MaxDrawBuffers", drawBuffers);
    if (es3) {
        constant("gl_MaxVertexOutputVectors", limits_.maxVaryingVectors);
        constant("gl_MaxFragmentInputVectors", limits_.maxVaryingVectors);
        constant("gl_MinProgramTexelOffset", -8);
        constant("gl_MaxProgramTexelOffset", 7);
    } else {
        constant("gl_MaxVaryingVectors", limits_.maxVaryingVectors);
    }
}

// --- types and qualifiers --------------------------------------------------

bool Parser::builtinType(std::string_view s, Type& out) const {
    const auto set = [&](Type t) { out = t; return true; };
    const auto sampler = [&](Dim dim, Basic of, bool shadow) {
        Type t;
        t.basic = Basic::Sampler;
        t.dim = dim;
        t.sampled = of;
        t.shadow = shadow;
        return set(t);
    };
    const auto digit = [&](size_t i) { return s[i] >= '2' && s[i] <= '4' ? s[i] - '0' : 0; };
    const bool es3 = dialect_ == Dialect::Es300;
    if (s == "float") return set(vec(Basic::Float, 1));
    if (s == "int") return set(vec(Basic::Int, 1));
    if (s == "bool") return set(vec(Basic::Bool, 1));
    if (s == "void") return set(Type{});
    if (s == "uint") return es3 && set(vec(Basic::Uint, 1));
    if (s.size() == 4 && s.substr(0, 3) == "vec" && digit(3)) return set(vec(Basic::Float, digit(3)));
    if (s.size() == 5 && s.substr(1, 3) == "vec" && digit(4)) {
        if (s[0] == 'i') return set(vec(Basic::Int, digit(4)));
        if (s[0] == 'b') return set(vec(Basic::Bool, digit(4)));
        return s[0] == 'u' && es3 && set(vec(Basic::Uint, digit(4)));
    }
    if (s.size() == 4 && s.substr(0, 3) == "mat" && digit(3)) return set(mat(digit(3), digit(3)));
    if (es3 && s.size() == 6 && s.substr(0, 3) == "mat" && digit(3) && s[4] == 'x' && digit(5)) return set(mat(digit(3), digit(5)));
    if (s == "sampler2D") return sampler(Dim::D2, Basic::Float, false);
    if (s == "samplerCube") return sampler(Dim::Cube, Basic::Float, false);
    if (!es3) return false;
    if (s == "sampler3D") return sampler(Dim::D3, Basic::Float, false);
    if (s == "sampler2DArray") return sampler(Dim::D2Array, Basic::Float, false);
    if (s == "sampler2DShadow") return sampler(Dim::D2, Basic::Float, true);
    if (s == "samplerCubeShadow") return sampler(Dim::Cube, Basic::Float, true);
    if (s == "sampler2DArrayShadow") return sampler(Dim::D2Array, Basic::Float, true);
    if (s.size() < 2 || (s[0] != 'i' && s[0] != 'u')) return false;
    const Basic of = s[0] == 'i' ? Basic::Int : Basic::Uint;
    s.remove_prefix(1);
    if (s == "sampler2D") return sampler(Dim::D2, of, false);
    if (s == "sampler3D") return sampler(Dim::D3, of, false);
    if (s == "samplerCube") return sampler(Dim::Cube, of, false);
    if (s == "sampler2DArray") return sampler(Dim::D2Array, of, false);
    return false;
}

// Whether a declaration starts here: a type that a name follows, not one that
// is constructed.
bool Parser::typeAhead() const {
    static const std::unordered_set<std::string_view> kStarts = {"const", "highp", "mediump", "lowp", "struct", "flat", "smooth", "centroid", "layout"};
    if (now().kind != Token::Kind::Name) return false;
    if (kStarts.count(now().text)) return dialect_ == Dialect::Es300 || (now().text != "layout" && now().text != "smooth" && now().text != "centroid") || ahead(1).kind == Token::Kind::Name;
    Type t;
    const Named* n = find(now().text);
    if (n ? !n->type : !builtinType(now().text, t)) return false;
    size_t k = 1;
    if (ahead(k).is("[")) {
        for (int depth = 0; ahead(k).kind != Token::Kind::End; ++k) {
            depth += ahead(k).is("[") ? 1 : ahead(k).is("]") ? -1 : 0;
            if (depth == 0) { ++k; break; }
        }
    }
    return ahead(k).kind == Token::Kind::Name || ahead(k).is(";");
}

void Parser::layout(Qualifiers& q) {
    need("(");
    do {
        const std::string id(now().text);
        const int line = now().line;
        ++at_;
        if (id == "std140") q.std140 = true;
        else if (id == "shared") q.shared = true;
        else if (id == "packed") q.packed = true;
        else if (id == "row_major") q.rowMajor = 1;
        else if (id == "column_major") q.rowMajor = 0;
        else if (id == "location") {
            need("=");
            q.location = constantInt("location")->value[0].i;
            if (q.location < 0) fail(line, id, "cannot be negative");
        } else fail(line, id, "not a layout qualifier");
    } while (eat(","));
    need(")");
    q.layout = true;
}

Parser::Qualifiers Parser::qualifiers() {
    Qualifiers q;
    q.line = now().line;
    const bool es3 = dialect_ == Dialect::Es300;
    for (;;) {
        bool* flag = is("const") ? &q.isConst : is("uniform") ? &q.uniform : is("invariant") ? &q.invariant : nullptr;
        if (!flag && es3) flag = is("in") ? &q.in : is("out") ? &q.out : is("flat") ? &q.flat : is("smooth") ? &q.smooth : is("centroid") ? &q.centroid : nullptr;
        if (!flag && !es3) flag = is("attribute") ? &q.attribute : is("varying") ? &q.varying : nullptr;
        if (flag) {
            if (*flag) fail("the qualifier is given twice");
            *flag = q.any = true;
            ++at_;
        } else if (is("highp") || is("mediump") || is("lowp")) {
            if (q.precision) fail("the precision is given twice");
            q.precision = true;  // every one is computed in 32 bits
            ++at_;
        } else if (es3 && is("layout")) {
            ++at_;
            layout(q);
            q.any = true;
        } else {
            break;
        }
    }
    if (q.isConst + q.in + q.out + q.uniform + q.attribute + q.varying > 1) fail(q.line, "qualifiers", "contradict each other");
    return q;
}

int Parser::arraySize() {
    const int line = now().line;
    const Expr* e = constantInt("array size");
    const int64_t n = e->type.basic == Basic::Int ? static_cast<int64_t>(e->value[0].i) : static_cast<int64_t>(e->value[0].u);
    if (n <= 0) fail(line, "[]", "an array's size must be a positive integer");
    if (n > static_cast<int64_t>(kMaxComponents)) fail(line, "[]", "the array is too large");
    return static_cast<int>(n);
}

Type Parser::arraySuffix(Type t) {
    if (!is("[")) return t;
    if (t.isArray()) fail("arrays of arrays are not supported");
    if (t.basic == Basic::Void) fail("an array of void");
    need("[");
    if (is("]") && dialect_ == Dialect::Es300) t.array = -1;
    else t.array = arraySize();
    need("]");
    if (is("[")) fail("arrays of arrays are not supported");
    return t;
}

Type Parser::typeSpecifier() {
    while (is("highp") || is("mediump") || is("lowp")) ++at_;
    Type t;
    if (eat("struct")) {
        t.basic = Basic::Struct;
        t.def = structDefinition();
    } else {
        const Named* n = now().kind == Token::Kind::Name ? find(now().text) : nullptr;
        if (n && n->type) {
            t.basic = Basic::Struct;
            t.def = n->type;
        } else if (now().kind != Token::Kind::Name || n || !builtinType(now().text, t)) {
            fail("syntax error, a type is expected");
        }
        ++at_;
    }
    return dialect_ == Dialect::Es300 ? arraySuffix(t) : t;
}

const StructDef* Parser::structDefinition() {
    Deeper deeper(*this);
    if (structDepth_ >= kMaxStructNesting) fail(now().line, "", "structures are nested too deeply");
    struct StructDepthGuard {
        int& depth;
        explicit StructDepthGuard(int& d) : depth(d) { ++depth; }
        ~StructDepthGuard() { --depth; }
    } structGuard(structDepth_);
    StructDef& def = out_.structs.emplace_back();
    const int line = now().line;
    if (!is("{")) def.name = name("a structure's name");
    need("{");
    while (!eat("}")) {
        const Type base = typeSpecifier();
        do {
            Field f;
            const int at = now().line;
            f.name = name("a member's name");
            f.type = arraySuffix(base);
            if (f.type.basic == Basic::Void || f.type.array < 0) fail(at, f.name, "cannot be a " + typeName(f.type));
            for (const Field& o : def.fields)
                if (o.name == f.name) fail(at, f.name, "the structure has this member already");
            def.hasSampler = def.hasSampler || contains(f.type, Basic::Sampler);
            if (f.type.def) def.nesting = std::max(def.nesting, f.type.def->nesting + 1);
            def.fields.push_back(std::move(f));
        } while (eat(","));
        need(";");
    }
    if (def.fields.empty()) fail(line, def.name, "a structure needs a member");
    if (def.nesting > kMaxStructNesting) fail(line, def.name, "structures are nested too deeply");
    if (!def.name.empty()) declare(def.name, Named{nullptr, &def, nullptr}, line);
    return &def;
}

void Parser::precisionStatement() {
    need("precision");
    if (!eat("highp") && !eat("mediump") && !eat("lowp")) fail("a precision is expected");
    Type t;
    if (now().kind != Token::Kind::Name || !builtinType(now().text, t) ||
        !(t == vec(Basic::Float, 1) || t == vec(Basic::Int, 1) || t.basic == Basic::Sampler))
        fail("only a float, an int or a sampler has a default precision");
    ++at_;
    need(";");
}

// --- the outermost level ---------------------------------------------------

void Parser::run() {
    while (now().kind != Token::Kind::End) external();
    finish();
}

void Parser::external() {
    if (eat(";")) return;
    if (is("precision")) return precisionStatement();
    if (is("invariant") && ahead().kind == Token::Kind::Name && (ahead(2).is(";") || ahead(2).is(","))) return invariantStatement();
    const Qualifiers q = qualifiers();
    if (q.layout && q.uniform && eat(";")) {
        if (q.rowMajor >= 0) defaultRowMajor_ = q.rowMajor;
        return;
    }
    if (q.uniform && dialect_ == Dialect::Es300 && now().kind == Token::Kind::Name && ahead().is("{") && !is("struct")) return uniformBlock(q);
    const Type type = typeSpecifier();
    if (now().kind == Token::Kind::Name && ahead().is("(")) {
        if (q.any) fail("a function's result has no qualifiers");
        return function(type);
    }
    if (eat(";")) return;
    globalVariables(q, type);
}

void Parser::invariantStatement() {
    need("invariant");
    do {
        const Named* n = now().kind == Token::Kind::Name ? find(now().text) : nullptr;
        const Var* v = n ? n->var : nullptr;
        const bool ok = v && (v->storage == Storage::Out || (v->storage == Storage::BuiltIn && v->builtin != BuiltInVar::FrontFacing) || (v->storage == Storage::In && dialect_ == Dialect::Es100));
        if (!ok) fail("only an output can be invariant");
        const_cast<Var*>(v)->invariant = true;  // one of out_.vars
        ++at_;
    } while (eat(","));
    need(";");
}

void Parser::uniformBlock(const Qualifiers& q) {
    BlockDef& b = out_.blockDefs.emplace_back();
    const int line = now().line;
    b.name = name("a block's name");
    for (const BlockDef* o : out_.blocks)
        if (o->name == b.name) fail(line, b.name, "redefinition of a uniform block");
    if (q.location >= 0) fail(line, "location", "a uniform block has none");
    b.rowMajor = (q.rowMajor >= 0 ? q.rowMajor : defaultRowMajor_) != 0;
    b.body.name = b.name;
    need("{");
    while (!eat("}")) {
        const Qualifiers m = qualifiers();
        if (m.isConst || m.in || m.out || m.flat || m.smooth || m.centroid || m.invariant || m.std140 || m.shared || m.packed || m.location >= 0)
            fail(m.line, b.name, "a member of a uniform block has a qualifier it cannot have");
        const Type base = typeSpecifier();
        do {
            Field f;
            const int at = now().line;
            f.name = name("a member's name");
            f.type = arraySuffix(base);
            f.rowMajor = m.rowMajor;
            if (f.type.basic == Basic::Void || f.type.array < 0 || contains(f.type, Basic::Sampler)) fail(at, f.name, "a uniform block cannot have a " + typeName(f.type));
            for (const Field& o : b.body.fields)
                if (o.name == f.name) fail(at, f.name, "the block has this member already");
            b.body.fields.push_back(std::move(f));
        } while (eat(","));
        need(";");
    }
    if (b.body.fields.empty()) fail(line, b.name, "a uniform block needs a member");
    out_.blocks.push_back(&b);
    if (now().kind == Token::Kind::Name) {
        const int at = now().line;
        b.instance = name("a block's instance name");
        if (eat("[")) { b.count = arraySize(); need("]"); }
        Type t;
        t.basic = Basic::Struct;
        t.def = &b.body;
        t.array = b.count;
        Var* v = makeVar(b.instance, t, Storage::Block, at);
        v->readOnly = true;
        v->block = &b;
        out_.globals.push_back(v);
        declare(b.instance, Named{v, nullptr, nullptr}, at);
    } else {
        for (size_t k = 0; k < b.body.fields.size(); ++k) {
            Var* v = makeVar(b.body.fields[k].name, b.body.fields[k].type, Storage::BlockMember, line);
            v->readOnly = true;
            v->block = &b;
            v->member = static_cast<int>(k);
            out_.globals.push_back(v);
            declare(v->name, Named{v, nullptr, nullptr}, line);
        }
    }
    need(";");
}

void Parser::checkInterface(const Qualifiers& q, const Type& t, const std::string& n, int line) const {
    const bool es3 = dialect_ == Dialect::Es300, vertex = stage_ == Stage::Vertex;
    const bool attribute = q.attribute || (vertex && q.in), output = !vertex && q.out;
    const bool varying = q.varying || (vertex ? q.out : q.in);
    if (q.attribute && !vertex) fail(line, n, "only a vertex shader has attributes");
    if (attribute && (t.isArray() || t.basic == Basic::Struct || t.basic == Basic::Bool || (!es3 && t.basic != Basic::Float)))
        fail(line, n, "an attribute cannot be a " + typeName(t));
    if (varying) {
        if (contains(t, Basic::Bool) || (!es3 && (t.basic != Basic::Float))) fail(line, n, "a varying cannot be a " + typeName(t));
        if (t.basic == Basic::Struct && t.isArray()) fail(line, n, "a varying cannot be an array of structures");
        if (es3 && !q.flat && (contains(t, Basic::Int) || contains(t, Basic::Uint))) fail(line, n, "an integer varying must be flat");
        if (t.basic == Basic::Struct)
            for (const Field& f : t.def->fields)
                if (f.type.isArray() || f.type.basic == Basic::Struct) fail(line, n, "a varying's structure has only scalars, vectors and matrices");
    }
    if (output && (t.isMatrix() || t.cols > 1 || t.basic == Basic::Struct || t.basic == Basic::Bool)) fail(line, n, "a fragment's output cannot be a " + typeName(t));
    if ((q.flat || q.smooth || q.centroid) && !varying) fail(line, n, "only a varying is interpolated");
    if (q.location >= 0 && !(attribute || output)) fail(line, n, "only an attribute or a fragment's output has a location");
    if (q.invariant && !(varying || output)) fail(line, n, "only an output can be invariant");
    if (!q.uniform && contains(t, Basic::Sampler)) fail(line, n, "a sampler must be a uniform or a function's parameter");
    if (q.std140 || q.shared || q.packed || q.rowMajor >= 0) fail(line, n, "only a uniform block has this layout");
}

void Parser::globalVariables(const Qualifiers& q, Type base) {
    do {
        const int line = now().line;
        const std::string n = name("a name");
        const Type type = arraySuffix(base);
        if (type.basic == Basic::Void) fail(line, n, "cannot be void");
        checkInterface(q, type, n, line);
        const bool vertex = stage_ == Stage::Vertex;
        const bool in = q.attribute || q.in || (q.varying && !vertex), out = q.out || (q.varying && vertex);
        Var* v = makeVar(n, type, q.uniform ? Storage::Uniform : in ? Storage::In : out ? Storage::Out : Storage::Global, line);
        v->readOnly = q.uniform || in || q.isConst;
        v->flat = q.flat;
        v->centroid = q.centroid;
        v->invariant = q.invariant || (in_.invariantAll && vertex && out);
        v->location = q.location;
        if (eat("=")) {
            if (q.uniform || in || out) fail(line, n, "cannot be initialised");
            const Expr* init = assignment();
            v->isConst = q.isConst;
            initialise(*v, init, line);
        } else if (q.isConst) {
            fail(line, n, "a constant needs a value");
        }
        if (v->type.array < 0) fail(line, n, "the array needs a size");
        out_.globals.push_back(v);
        declare(n, Named{v, nullptr, nullptr}, line);
    } while (eat(","));
    need(";");
}

// `v` is const if it says so already; `init` is what it is or starts as.
void Parser::initialise(Var& v, const Expr* init, int line) {
    if (v.type.array < 0 && init->type.isArray()) v.type.array = init->type.array;
    if (!(v.type == init->type)) fail(line, v.name, "cannot convert from '" + typeName(init->type) + "' to '" + typeName(v.type) + "'");
    if (v.type.isArray() && dialect_ == Dialect::Es100) fail(line, v.name, "an array cannot be initialised");
    if (v.isConst) {
        if (init->kind != Expr::Kind::Const) fail(line, v.name, "a constant's value must be a constant expression");
        v.value = init->value;
    }
    v.init = init;
}

void Parser::function(Type ret) {
    const int line = now().line;
    const std::string n = name("a function's name");
    if (scopes_.size() != 2) fail(line, n, "a function is defined within another");
    if (dialect_ == Dialect::Es300 && isBuiltin(n, dialect_)) fail(line, n, "a built-in function cannot be redefined");
    if (contains(ret, Basic::Sampler)) fail(line, n, "a function cannot return a sampler");
    need("(");
    std::vector<const Var*> params;
    if (is("void") && ahead().is(")")) ++at_;
    while (!is(")")) {
        const int at = now().line;
        const bool isConst = eat("const");
        const bool inout = eat("inout"), out = !inout && eat("out");
        if (!inout && !out) eat("in");
        Type t = typeSpecifier();
        std::string p;
        if (now().kind == Token::Kind::Name) p = name("a parameter's name");
        t = arraySuffix(t);
        if (t.basic == Basic::Void || t.array < 0) fail(at, p, "a parameter cannot be a " + typeName(t));
        if ((out || inout) && contains(t, Basic::Sampler)) fail(at, p, "a sampler cannot be written");
        if (isConst && (out || inout)) fail(at, p, "a constant cannot be written");
        Var* v = makeVar(p, t, inout ? Storage::ParamInOut : out ? Storage::ParamOut : Storage::ParamIn, at);
        v->readOnly = isConst || t.basic == Basic::Sampler;
        params.push_back(v);
        if (!eat(",")) break;
        if (is(")")) fail("syntax error, a parameter is expected");
    }
    need(")");
    if (n == "main" && (!params.empty() || ret.basic != Basic::Void)) fail(line, n, "must be void and take nothing");

    Named& named = scopes_.back()[n];
    if (named.var || named.type) fail(line, n, "redefinition");
    if (!named.funcs) named.funcs = &funcSets_.emplace_back();
    Func* f = nullptr;
    for (Func* o : named.funcs->of) {
        bool same = o->params.size() == params.size();
        for (size_t k = 0; same && k < params.size(); ++k) same = o->params[k]->type == params[k]->type;
        if (!same) continue;
        if (!(o->ret == ret)) fail(line, n, "overloaded functions must have the same return type for the same parameters");
        for (size_t k = 0; k < params.size(); ++k)
            if (o->params[k]->storage != params[k]->storage) fail(line, n, "is declared with other qualifiers");
        f = o;
    }
    if (!f) {
        f = &out_.functions.emplace_back();
        f->name = n;
        f->ret = ret;
        named.funcs->of.push_back(f);
        out_.funcs.push_back(f);
    }
    f->params = params;
    f->line = line;
    if (eat(";")) return;
    if (f->defined) fail(line, n, "function already has a body");
    f->defined = true;
    if (n == "main") out_.main = f;
    func_ = f;
    scopes_.emplace_back();
    for (const Var* p : params)
        if (!p->name.empty()) declare(p->name, Named{p, nullptr, nullptr}, p->line);
    f->body = compound(false);
    scopes_.pop_back();
    func_ = nullptr;
}

void Parser::finish() {
    if (!out_.main) fail(now().line, "main", "missing main()");
    // Every function called has a body, and none calls itself, through others or not.
    constexpr int kMaxCalls = 256;               // one within another
    std::unordered_map<const Func*, int> state;  // -1: being followed; else the calls within it, itself with them
    const auto follow = [&](const auto& self, const Func* f, int depth) -> void {
        if (!f->defined) fail(f->line, f->name, "the function is called and has no body");
        state[f] = -1;
        int within = 0;
        for (const Func* c : f->calls) {
            if (state[c] == -1) fail(c->line, c->name, "recursive function call");
            if (depth >= kMaxCalls) fail(f->line, f->name, "calls are nested too deeply");
            if (state[c] == 0) self(self, c, depth + 1);
            within = std::max(within, state[c]);
        }
        if (within >= kMaxCalls) fail(f->line, f->name, "calls are nested too deeply");
        state[f] = within + 1;
    };
    for (const Func* f : out_.funcs)
        if (f->defined && state[f] == 0) follow(follow, f, 0);
}

// --- statements ------------------------------------------------------------

Stmt* Parser::add(std::vector<const Stmt*>& out, Stmt::Kind kind) {
    Stmt& s = out_.stmts.emplace_back();
    s.kind = kind;
    out.push_back(&s);
    return &s;
}

std::vector<const Stmt*> Parser::compound(bool ownScope) {
    if (ownScope) scopes_.emplace_back();
    std::vector<const Stmt*> out;
    need("{");
    while (!eat("}")) statement(out);
    if (ownScope) scopes_.pop_back();
    return out;
}

// What an if or a loop holds: one statement, or several, in a scope of its own.
std::vector<const Stmt*> Parser::scoped() {
    if (is("{")) return compound(true);
    std::vector<const Stmt*> out;
    scopes_.emplace_back();
    statement(out);
    scopes_.pop_back();
    return out;
}

void Parser::statement(std::vector<const Stmt*>& out) {
    Deeper deeper(*this);
    const int line = now().line;
    if (eat(";")) return;
    if (is("{")) {
        std::vector<const Stmt*> body = compound(true);
        add(out, Stmt::Kind::Block)->body = std::move(body);
    } else if (eat("if")) {
        need("(");
        const Expr* c = expression();
        need(")");
        if (!(c->type == vec(Basic::Bool, 1))) fail(line, "if", "the condition is a " + typeName(c->type) + ", not a bool");
        std::vector<const Stmt*> then = scoped(), other;
        if (eat("else")) other = scoped();
        if (c->kind == Expr::Kind::Const) {
            // Only what is run is there: what it alone uses is not used.
            add(out, Stmt::Kind::Block)->body = std::move(c->value[0].u ? then : other);
            return;
        }
        Stmt* s = add(out, Stmt::Kind::If);
        s->expr = c;
        s->body = std::move(then);
        s->other = std::move(other);
    } else if (is("for") || is("while") || is("do")) {
        loop(out);
    } else if (dialect_ == Dialect::Es300 && is("switch")) {
        switchStatement(out);
    } else if (is("case") || is("default")) {
        fail("a label is only for a switch, and directly in it");
    } else if (eat("return")) {
        const Expr* v = is(";") ? nullptr : expression();
        need(";");
        const Type got = v ? v->type : Type{};
        if (!(got == func_->ret)) fail(line, "return", "function returns a " + typeName(func_->ret) + ", not a " + typeName(got));
        add(out, Stmt::Kind::Return)->expr = v;
    } else if (eat("break")) {
        need(";");
        if (!loops_ && !switches_) fail(line, "break", "is not in a loop or a switch");
        add(out, Stmt::Kind::Break);
    } else if (eat("continue")) {
        need(";");
        if (!loops_) fail(line, "continue", "is not in a loop");
        add(out, Stmt::Kind::Continue);
    } else if (is("discard")) {
        ++at_;
        need(";");
        if (stage_ != Stage::Fragment) fail(line, "discard", "is only for a fragment shader");
        add(out, Stmt::Kind::Discard);
    } else if (is("precision")) {
        precisionStatement();
    } else if (typeAhead()) {
        localDeclaration(out);
    } else {
        const Expr* e = expression();
        need(";");
        if (e->effects) add(out, Stmt::Kind::Expr)->expr = e;
    }
}

void Parser::localDeclaration(std::vector<const Stmt*>& out) {
    const Qualifiers q = qualifiers();
    if (q.uniform || q.in || q.out || q.attribute || q.varying || q.flat || q.smooth || q.centroid || q.layout || q.invariant)
        fail(q.line, "qualifiers", "a local variable can only be const");
    const Type base = typeSpecifier();
    if (eat(";")) return;
    do {
        const int line = now().line;
        const std::string n = name("a name");
        const Type type = arraySuffix(base);
        if (type.basic == Basic::Void || contains(type, Basic::Sampler)) fail(line, n, "a variable cannot be a " + typeName(type));
        Var* v = makeVar(n, type, Storage::Local, line);
        const Expr* init = nullptr;
        if (eat("=")) {
            init = assignment();
            v->isConst = v->readOnly = q.isConst;
            initialise(*v, init, line);
        } else if (q.isConst) {
            fail(line, n, "a constant needs a value");
        }
        if (v->type.array < 0) fail(line, n, "the array needs a size");
        declare(n, Named{v, nullptr, nullptr}, line);
        if (v->isConst) continue;
        Stmt* s = add(out, Stmt::Kind::Decl);
        s->var = v;
        s->expr = init;
    } while (eat(","));
    need(";");
}

// A loop's condition, which may declare the variable it tests.
const Expr* Parser::condition(const Var*& declared) {
    const int line = now().line;
    const Expr* c = nullptr;
    if (typeAhead()) {
        const Qualifiers q = qualifiers();
        const Type t = typeSpecifier();
        const std::string n = name("a name");
        need("=");
        Var* v = makeVar(n, t, Storage::Local, line);
        v->readOnly = q.isConst;
        c = assignment();
        initialise(*v, c, line);
        declare(n, Named{v, nullptr, nullptr}, line);
        declared = v;
    } else {
        c = expression();
    }
    if (!(c->type == vec(Basic::Bool, 1))) fail(line, "condition", "is a " + typeName(c->type) + ", not a bool");
    return c;
}

void Parser::loop(std::vector<const Stmt*>& out) {
    const int line = now().line;
    // WebGL holds GLSL ES 1.00 to that language's appendix A.
    if (dialect_ == Dialect::Es100 && !is("for")) fail("only a 'for' loop can be used in GLSL ES 1.00");
    ++loops_;
    if (eat("do")) {
        std::vector<const Stmt*> body = scoped();
        --loops_;
        need("while");
        need("(");
        const Expr* c = expression();
        if (!(c->type == vec(Basic::Bool, 1))) fail(line, "while", "the condition is a " + typeName(c->type) + ", not a bool");
        need(")");
        need(";");
        Stmt* s = add(out, Stmt::Kind::DoWhile);
        s->expr = c;
        s->body = std::move(body);
        return;
    }
    scopes_.emplace_back();
    std::vector<const Stmt*> whole;
    const Var* declared = nullptr;
    const Expr *c = nullptr, *step = nullptr;
    if (eat("while")) {
        need("(");
        c = condition(declared);
        need(")");
    } else {
        need("for");
        need("(");
        if (!eat(";")) {
            if (typeAhead()) localDeclaration(whole);
            else {
                const Expr* e = expression();
                need(";");
                add(whole, Stmt::Kind::Expr)->expr = e;
            }
        }
        if (!is(";")) c = condition(declared);
        need(";");
        if (!is(")")) step = expression();
        need(")");
    }
    std::vector<const Stmt*> body = scoped();
    --loops_;
    Stmt* s = add(whole, Stmt::Kind::Loop);
    s->expr = c;
    s->condVar = declared;
    s->step = step;
    s->body = std::move(body);
    scopes_.pop_back();
    add(out, Stmt::Kind::Block)->body = std::move(whole);
}

void Parser::switchStatement(std::vector<const Stmt*>& out) {
    const int line = now().line;
    need("switch");
    need("(");
    const Expr* v = expression();
    need(")");
    if (!v->type.isScalar() || !v->type.isInteger()) fail(line, "switch", "is on a " + typeName(v->type) + ", not an integer");
    need("{");
    scopes_.emplace_back();
    ++switches_;
    std::vector<const Stmt*> body;
    std::unordered_set<int32_t> labels;
    bool hasDefault = false;
    while (!eat("}")) {
        const int at = now().line;
        if (eat("case")) {
            const Expr* l = constantInt("case");
            need(":");
            if (!(l->type == v->type)) fail(at, "case", "the label is a " + typeName(l->type) + " and the switch is on a " + typeName(v->type));
            if (!labels.insert(l->value[0].i).second) fail(at, "case", "the label is there twice");
            add(body, Stmt::Kind::Case)->label = l->value[0].i;
        } else if (eat("default")) {
            need(":");
            if (hasDefault) fail(at, "default", "is there twice");
            hasDefault = true;
            add(body, Stmt::Kind::Default);
        } else {
            if (body.empty()) fail("a statement is before the switch's first label");
            statement(body);
        }
    }
    if (!body.empty() && (body.back()->kind == Stmt::Kind::Case || body.back()->kind == Stmt::Kind::Default)) fail(line, "switch", "ends in a label with no statement");
    --switches_;
    scopes_.pop_back();
    Stmt* s = add(out, Stmt::Kind::Switch);
    s->expr = v;
    s->body = std::move(body);
}

} // namespace bro::webgl::essl
