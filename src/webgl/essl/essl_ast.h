#pragma once

// What a GLSL ES shader is after it is read and checked: its types, its
// variables and functions, and its code as a tree in which every expression has
// a type, every name is resolved and every constant expression is a value.

#include <cstdint>
#include <deque>
#include <memory>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace bro::webgl::essl {

enum class Stage : uint8_t { Vertex, Fragment };
enum class Dialect : uint8_t { Es100, Es300 };

/// A shader that does not compile: where, at what, and why.
struct CompileError {
    int line = 0;
    std::string token;
    std::string message;
};

enum class Basic : uint8_t { Void, Float, Int, Uint, Bool, Sampler, Struct };
enum class Dim : uint8_t { D2, D3, Cube, D2Array };

struct StructDef;

struct Type {
    Basic basic = Basic::Void;
    uint8_t cols = 1;  // a matrix has more than one
    uint8_t rows = 1;
    Dim dim = Dim::D2;               // of a sampler,
    Basic sampled = Basic::Float;    // what it reads,
    bool shadow = false;             // and whether it compares
    const StructDef* def = nullptr;
    int array = 0;  // elements; 0: not an array, -1: `[]`

    bool isArray() const { return array != 0; }
    bool isStruct() const { return basic == Basic::Struct && !array; }
    bool isMatrix() const { return cols > 1 && !array; }
    bool isVector() const { return cols == 1 && rows > 1 && !array; }
    bool isNumeric() const { return !array && (basic == Basic::Float || basic == Basic::Int || basic == Basic::Uint); }
    bool isInteger() const { return !array && (basic == Basic::Int || basic == Basic::Uint); }
    bool isScalar() const { return cols == 1 && rows == 1 && !array && basic >= Basic::Float && basic <= Basic::Bool; }
    bool isSampler() const { return basic == Basic::Sampler && !array; }
    Type element() const { Type t = *this; t.array = 0; return t; }
    Type column() const { Type t = *this; t.cols = 1; return t; }
    Type scalar() const { Type t = *this; t.cols = t.rows = 1; t.array = 0; return t; }
    Type arrayOf(int n) const { Type t = *this; t.array = n; return t; }
    bool operator==(const Type& o) const {
        return basic == o.basic && cols == o.cols && rows == o.rows && array == o.array && def == o.def &&
               (basic != Basic::Sampler || (dim == o.dim && sampled == o.sampled && shadow == o.shadow));
    }
};

inline Type vec(Basic b, int n) { Type t; t.basic = b; t.rows = static_cast<uint8_t>(n); return t; }
inline Type mat(int cols, int rows) { Type t = vec(Basic::Float, rows); t.cols = static_cast<uint8_t>(cols); return t; }

struct Field {
    std::string name;
    Type type;
    int8_t rowMajor = -1;  // in a uniform block; -1: as what holds it
};
struct StructDef {
    std::string name;
    std::vector<Field> fields;
    bool hasSampler = false;
    int nesting = 1;
};

/// The type as the source writes it.
std::string typeName(const Type& t);
/// How many scalars the type is made of (samplers count one).
uint64_t componentCount(const Type& t);
/// Whether two types are the same by structure and name: for a uniform or a
/// varying that both stages declare, each with its own struct.
bool sameType(const Type& a, const Type& b);
bool contains(const Type& t, Basic b);

/// One scalar of a constant: by the type's own reading.
union Scalar {
    float f;
    int32_t i;
    uint32_t u = 0;
};
using Value = std::vector<Scalar>;

enum class Storage : uint8_t { Local, Global, In, Out, Uniform, Block, BlockMember, ParamIn, ParamOut, ParamInOut, BuiltIn };
enum class BuiltInVar : uint8_t {
    None, Position, PointSize, VertexID, InstanceID, FragCoord, FrontFacing, PointCoord, FragDepth, FragColor, FragData,
};

struct Expr;

struct BlockDef {
    std::string name;      // the block's, which GL knows it by
    std::string instance;  // empty: its members are globals
    StructDef body;
    bool rowMajor = false;
    int count = 0;  // an array of blocks; 0: one
};

struct Var {
    std::string name;
    Type type;
    Storage storage = Storage::Local;
    BuiltInVar builtin = BuiltInVar::None;
    bool readOnly = false;
    bool isConst = false;  // `value` is what it is
    bool flat = false;
    bool centroid = false;
    bool invariant = false;
    int location = -1;
    int line = 0;
    Value value;
    const Expr* init = nullptr;  // a global's, when it is not constant
    const BlockDef* block = nullptr;
    int member = 0;  // of the block, for BlockMember
};

enum class Op : uint8_t {
    Add, Sub, Mul, Div, Mod, And, Or, Xor, Shl, Shr,                     // arithmetic
    LogAnd, LogOr, LogXor, Eq, Ne, Lt, Gt, Le, Ge,                       // tests
    Neg, Plus, Not, BitNot, PreInc, PreDec, PostInc, PostDec, None,
};

enum class Fn : uint8_t {
    Radians, Degrees, Sin, Cos, Tan, Asin, Acos, Atan, Atan2, Sinh, Cosh, Tanh, Asinh, Acosh, Atanh,
    Pow, Exp, Log, Exp2, Log2, Sqrt, InverseSqrt, Abs, Sign, Floor, Ceil, Fract, Trunc, Round, RoundEven,
    Mod, Modf, Min, Max, Clamp, Mix, MixBool, Step, SmoothStep, IsNan, IsInf,
    FloatBitsToInt, FloatBitsToUint, IntBitsToFloat, UintBitsToFloat,
    PackSnorm2x16, UnpackSnorm2x16, PackUnorm2x16, UnpackUnorm2x16, PackHalf2x16, UnpackHalf2x16,
    Length, Distance, Dot, Cross, Normalize, FaceForward, Reflect, Refract,
    MatrixCompMult, OuterProduct, Transpose, Determinant, Inverse,
    LessThan, LessThanEqual, GreaterThan, GreaterThanEqual, Equal, NotEqual, Any, All, NotVec,
    DFdx, DFdy, Fwidth,
    Texture, TexelFetch, TextureSize,
};

/// How a texture function reads: its arguments follow the sampler and the
/// coordinate in this order.
struct TextureCall {
    bool proj = false;
    bool lod = false;
    bool grad = false;
    bool offset = false;
    bool bias = false;
};

struct Func;

struct Expr {
    enum class Kind : uint8_t {
        Const, Var, Member, Swizzle, Index, Unary, Binary, Assign, Ternary, Call, Construct, Builtin, Comma,
    } kind = Kind::Const;
    Op op = Op::None;
    Fn fn = Fn::Radians;
    TextureCall texture;
    bool effects = false;  // evaluating it does something, or costs enough not to do for nothing
    uint8_t swizzle[4] = {0, 0, 0, 0};  // `type` says how many
    uint16_t depth = 1;
    int member = 0;
    int line = 0;
    Type type;
    const Var* var = nullptr;
    const Func* func = nullptr;
    std::vector<const Expr*> args;
    Value value;
};

struct Stmt {
    enum class Kind : uint8_t {
        Expr, Decl, If, Loop, DoWhile, Switch, Case, Default, Block, Return, Break, Continue, Discard,
    } kind = Kind::Block;
    const Expr* expr = nullptr;   // the value, the condition
    const Expr* step = nullptr;   // a for's third part
    const Var* var = nullptr;     // Decl's; `expr` initialises it
    const Var* condVar = nullptr; // declared by a loop's condition
    std::vector<const Stmt*> body;
    std::vector<const Stmt*> other;  // an else
    int32_t label = 0;
};

struct Func {
    std::string name;
    Type ret;
    std::vector<const Var*> params;
    std::vector<const Stmt*> body;
    std::vector<const Func*> calls;
    bool defined = false;
    int line = 0;
};

/// What the context allows; the gl_Max constants say these too.
/// The extensions of GLSL ES 1.00 that WebGL 1 has, bits of a set.
enum Extension : uint8_t { kDerivatives = 1, kTextureLod = 2, kFragDepth = 4, kDrawBuffers = 8 };

struct Limits {
    /// Those the context has enabled. A shader has one of them if it asks for
    /// it too, with `#extension`.
    uint8_t extensions = 0;
    int maxVertexAttribs = 16;
    int maxDrawBuffers = 8;
    int maxVaryingVectors = 15;
    int maxVertexUniformVectors = 4096;
    int maxFragmentUniformVectors = 4096;
    int maxVertexTextureUnits = 16;
    int maxTextureUnits = 16;
    int maxCombinedTextureUnits = 32;
};

struct Shader {
    Stage stage = Stage::Vertex;
    Dialect dialect = Dialect::Es100;
    std::vector<Var*> globals;       // in the source's order
    std::vector<BlockDef*> blocks;
    std::vector<Func*> funcs;
    const Func* main = nullptr;
    int fragColorOutputs = 1;  // how many outputs gl_FragColor is written to: all, with EXT_draw_buffers

    // What the pointers above and in the tree point to.
    std::deque<Var> vars;
    std::deque<Expr> exprs;
    std::deque<Stmt> stmts;
    std::deque<Func> functions;
    std::deque<StructDef> structs;
    std::deque<BlockDef> blockDefs;
};

/// Read and check one shader. Null if it does not compile, and `log` says why
/// in the form a GL driver does ("ERROR: 0:12: 'x' : undeclared identifier").
std::unique_ptr<Shader> parse(std::string_view source, Stage stage, const Limits& limits, std::string& log);

/// The uses of the shader's globals by the code main reaches. A path is the
/// steps from the variable to the part used: a member or an element, -1 for
/// any element.
using Path = std::vector<int>;
struct Uses {
    std::unordered_map<const Var*, std::vector<Path>> of;
    bool any(const Var* v) const { return of.count(v) != 0; }
    /// Whether the part at `path` may be read, itself or in a part of it.
    bool part(const Var* v, const Path& path) const;
};
Uses usesOf(const Shader& shader);

/// The variable an expression is a part of, and the way to it; false for one
/// that is not a part of a variable.
bool partOf(const Expr& e, const Var*& var, Path& path);

} // namespace bro::webgl::essl
