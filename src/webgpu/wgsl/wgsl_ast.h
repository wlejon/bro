#pragma once

// What a WGSL module is after it is read and checked. compile() makes a Module
// in which:
//
//   - every expression has a type, and none of the code a function runs has an
//     abstract one;
//   - every name is resolved: aliases, `const` declarations and lets that name
//     a texture or a sampler are gone, replaced by what they stand for;
//   - every constant expression is one Const node with its value, and every
//     const_assert has been checked and dropped;
//   - memory is read only by Load nodes: an expression that names memory has a
//     Reference type, and one that wants its value has a Load around it;
//   - no operand needs an implicit conversion: where WGSL converts, the operand
//     is a constant of the type wanted. Convert nodes are the conversions the
//     source writes (`f32(i)`, `vec3f(v)`);
//   - functions are listed with a callee before its callers, and code that
//     cannot be reached is left out.
//
// An override-expression stays a tree of nodes with stage Override until
// resolveOverrides() has the pipeline's constants; evaluate() then gives its
// value, and the size of anything it sizes.

#include "webgpu/wgsl/wgsl_types.h"

#include <array>
#include <memory>
#include <optional>
#include <unordered_map>

namespace bro::webgpu::wgsl {

enum class Severity : uint8_t { Error, Warning, Info, Off };

/// One diagnostic, placed as GPUCompilationMessage places it: lines and columns
/// count from 1, and columns, offset and length are in UTF-16 code units.
/// All zero for one that is about no place in the source.
struct Message {
    Severity severity = Severity::Error;
    std::string text;
    uint32_t line = 0;
    uint32_t column = 0;
    uint64_t offset = 0;
    uint64_t length = 0;
};

/// The parts of the language a device turns on.
struct Options {
    bool f16 = false;                // enable f16
    bool clipDistances = false;      // enable clip_distances
    bool dualSourceBlending = false; // enable dual_source_blending
    bool subgroups = false;          // enable subgroups
    bool primitiveIndex = false;     // enable primitive_index
    bool uniformStandardLayout = false;  // buffers in `uniform` need no 16-byte array strides
    uint32_t maxClipDistances = 8;
};

/// One scalar of a constant, by its type: `i` for a bool (0 or 1) and every
/// integer, `f` for every float. The value is always one the type has: an f32's
/// is exactly a float.
union Scalar {
    int64_t i = 0;
    double f;
};
/// A constant as its scalars in order: an array by its elements, a structure by
/// its members, a matrix by its columns.
using Value = std::vector<Scalar>;

enum class Op : uint8_t {
    Add, Sub, Mul, Div, Mod, And, Or, Xor, Shl, Shr,
    LogAnd, LogOr, Eq, Ne, Lt, Gt, Le, Ge,
    Neg, Not, BitNot, None,
};

enum class Fn : uint8_t {
    // Of values alone: these can be constant.
    All, Any, Select,
    Abs, Acos, Acosh, Asin, Asinh, Atan, Atanh, Atan2, Ceil, Clamp, Cos, Cosh, CountLeadingZeros, CountOneBits, CountTrailingZeros,
    Cross, Degrees, Determinant, Distance, Dot, Dot4U8Packed, Dot4I8Packed, Exp, Exp2, ExtractBits, FaceForward, FirstLeadingBit,
    FirstTrailingBit, Floor, Fma, Fract, Frexp, InsertBits, InverseSqrt, Ldexp, Length, Log, Log2, Max, Min, Mix, Modf, Normalize,
    Pow, QuantizeToF16, Radians, Reflect, Refract, ReverseBits, Round, Saturate, Sign, Sin, Sinh, SmoothStep, Sqrt, Step, Tan, Tanh,
    Transpose, Trunc,
    Pack4x8Snorm, Pack4x8Unorm, Pack4xI8, Pack4xU8, Pack4xI8Clamp, Pack4xU8Clamp, Pack2x16Snorm, Pack2x16Unorm, Pack2x16Float,
    Unpack4x8Snorm, Unpack4x8Unorm, Unpack4xI8, Unpack4xU8, Unpack2x16Snorm, Unpack2x16Unorm, Unpack2x16Float,
    // Derivatives.
    Dpdx, DpdxCoarse, DpdxFine, Dpdy, DpdyCoarse, DpdyFine, Fwidth, FwidthCoarse, FwidthFine,
    // Of memory: args[0] is a pointer.
    ArrayLength, WorkgroupUniformLoad,
    AtomicLoad, AtomicStore, AtomicAdd, AtomicSub, AtomicMax, AtomicMin, AtomicAnd, AtomicOr, AtomicXor, AtomicExchange,
    AtomicCompareExchangeWeak,
    StorageBarrier, TextureBarrier, WorkgroupBarrier,
    // Textures: Expr::texture says which argument is which.
    TextureDimensions, TextureNumLayers, TextureNumLevels, TextureNumSamples, TextureLoad, TextureStore, TextureGather,
    TextureGatherCompare, TextureSample, TextureSampleBias, TextureSampleCompare, TextureSampleCompareLevel, TextureSampleGrad,
    TextureSampleLevel, TextureSampleBaseClampToEdge,
    // Subgroups.
    SubgroupAdd, SubgroupExclusiveAdd, SubgroupInclusiveAdd, SubgroupMul, SubgroupExclusiveMul, SubgroupInclusiveMul,
    SubgroupAll, SubgroupAny, SubgroupAnd, SubgroupOr, SubgroupXor, SubgroupMax, SubgroupMin, SubgroupBallot, SubgroupBroadcast,
    SubgroupBroadcastFirst, SubgroupElect, SubgroupShuffle, SubgroupShuffleDown, SubgroupShuffleUp, SubgroupShuffleXor,
    QuadBroadcast, QuadSwapDiagonal, QuadSwapX, QuadSwapY,
};

/// Which of a texture function's args is which; -1 for one it has not.
struct TextureOperands {
    int8_t texture = -1;
    int8_t sampler = -1;
    int8_t coords = -1;
    int8_t arrayIndex = -1;   // i32 or u32
    int8_t level = -1;        // an f32, or an i32 or u32 for a load, a size or a depth texture
    int8_t bias = -1;
    int8_t ddx = -1;
    int8_t ddy = -1;
    int8_t depthRef = -1;
    int8_t offset = -1;       // a Const vector of i32
    int8_t component = -1;    // a Const, 0 to 3
    int8_t sampleIndex = -1;
    int8_t value = -1;        // what textureStore writes
};

/// When a value is known: as the module is made, as a pipeline is, or as it runs.
enum class Stage : uint8_t { Const, Override, Runtime };

struct Func;

struct Expr {
    enum class Kind : uint8_t {
        Const,      // `value`
        Var,        // `var`: a Reference to a variable in memory, else the value of a let, a parameter or an override
        Load,       // the value at args[0], a Reference. `type` is what is in memory
        AddressOf,  // the Pointer that args[0], a Reference, is
        Deref,      // the Reference that args[0], a Pointer, is
        Member,     // member `member` of args[0]: a structure, or a Reference to one, and then a Reference itself
        Index,      // args[0][args[1]]: an element, a column or a component of a value or of a Reference (and then one
                    // itself). The index is an i32 or a u32. `v.y` of a vector in memory is Index by a Const u32
        Swizzle,    // of args[0], a vector's value: `swizzle` says which component each of `type`'s is
        Unary,      // `op` args[0]: Neg, Not (of bools), BitNot
        Binary,     // args[0] `op` args[1]. Operands have one component type, and Shl and Shr a u32 count. For arithmetic
                    // one may be a scalar and the other a vector; Mul has the matrix products too. LogAnd and LogOr do not
                    // evaluate args[1] when args[0] decides. And and Or are of bools as well as of integers
        Call,       // `func`, with args
        Builtin,    // `fn`, with args
        Splat,      // a vector, each component args[0]
        Construct,  // a vector of scalars and vectors end to end, a matrix of its columns, an array of its elements, a
                    // structure of its members. A zero value is a Const
        Convert,    // args[0], a scalar, vector or matrix, component by component to `type`'s component
        Bitcast,    // args[0]'s bits as `type`
    };
    Kind kind = Kind::Const;
    Stage stage = Stage::Const;
    Op op = Op::None;
    Fn fn = Fn::All;
    TextureOperands texture;
    uint8_t swizzle[4] = {0, 0, 0, 0};
    uint16_t depth = 1;  // of the tree
    int member = 0;
    Span span;
    const Type* type = nullptr;
    const wgsl::Var* var = nullptr;
    const Func* func = nullptr;
    std::vector<const Expr*> args;
    Value value;

    bool isConst() const { return kind == Kind::Const; }
};

struct Var {
    enum class Kind : uint8_t {
        Memory,    // a `var`: in `space`
        Let,       // a value, of `init`, which may be a pointer
        Param,     // of a function; may be a pointer, a texture or a sampler
        Override,  // a pipeline constant
    };
    std::string name;
    Kind kind = Kind::Memory;
    const Type* type = nullptr;       // of what it holds
    const Type* reference = nullptr;  // for Memory: the type of its name as an expression
    AddressSpace space = AddressSpace::None;  // Handle for a texture or a sampler, whose name gives the value itself
    Access access = Access::ReadWrite;
    int group = -1;
    int binding = -1;
    int id = -1;                  // @id of an override
    int index = -1;               // of a parameter
    uint32_t order = 0;           // counts a function's declarations
    const Expr* init = nullptr;   // null: a zero value, an override with no default, a resource
    IoAttributes io;              // of an entry point's parameter
    Span span;

    bool isResource() const { return group >= 0; }
};

struct Stmt;
using Block = std::vector<const Stmt*>;

struct SwitchCase {
    std::vector<Scalar> selectors;  // of the switch's own type
    bool isDefault = false;         // which may have selectors beside
    Block body;                     // does not fall through
};

struct Stmt {
    enum class Kind : uint8_t {
        Block,     // `body`
        Declare,   // `var`, a Memory or a Let, with its `init`. A Memory without one becomes zero each time it is reached
        Assign,    // `target` = `expr`; or, where `op` is not None, `target` = Load(target) `op` `expr`, the target
                   // evaluated once and the operands typed as a Binary's. `i++` is `i += 1`
        Evaluate,  // `expr`, a call or what `_ =` has on its right, for its effects
        If,        // `expr`, `body`, `other`
        Switch,    // on `expr`, an i32 or a u32: `cases`, with one default
        Loop,      // while `expr` (null: always), `body`, then `continuing`, then out if `breakIf` (null: never). `for` and
                   // `while` are this too, a `for`'s initializer being before it in a Block
        Break, Continue,
        Return,    // `expr`, or null
        Discard,
    };
    Kind kind = Kind::Block;
    Op op = Op::None;
    Span span;
    const Expr* expr = nullptr;
    const Expr* target = nullptr;
    const Expr* breakIf = nullptr;
    const Var* var = nullptr;
    Block body;
    Block other;
    Block continuing;
    std::vector<SwitchCase> cases;
};

enum class ShaderStage : uint8_t { None, Vertex, Fragment, Compute };

struct Func {
    std::string name;
    std::vector<const Var*> params;
    const Type* result = nullptr;  // void for none
    IoAttributes resultIo;
    Block body;
    ShaderStage stage = ShaderStage::None;  // None: not an entry point
    std::array<const Expr*, 3> workgroupSize = {};  // Const or override expressions; a compute stage has all three
    bool mustUse = false;
    Span span;

    std::vector<const Func*> calls;   // each once
    std::vector<const Var*> globals;  // the module's variables and overrides it names itself, each once
};

/// One input or output of an entry point, its structures taken apart.
struct IoSlot {
    std::string name;
    const Type* type = nullptr;
    IoAttributes io;
    int param = -1;   // which parameter it is or is in; -1 for the result
    int member = -1;  // of the structure; -1 where the parameter or the result itself is it
};

/// A texture read through a sampler.
struct SampledPair {
    const Var* texture = nullptr;
    const Var* sampler = nullptr;
    bool operator==(const SampledPair&) const = default;
};

/// What a pipeline has to know of an entry point. The lists are of what it and
/// all it calls use.
struct EntryPoint {
    std::string name;
    ShaderStage stage = ShaderStage::None;
    const Func* func = nullptr;
    std::vector<IoSlot> inputs;
    std::vector<IoSlot> outputs;
    std::vector<const Var*> resources;      // by group and binding
    std::vector<const Var*> privates;
    std::vector<const Var*> workgroupVars;
    std::vector<const Var*> overrides;      // those that initialize or size others included
    std::vector<SampledPair> sampled;
    bool usesDiscard = false;
    bool usesSubgroups = false;

    const IoSlot* input(BuiltinValue b) const;
    const IoSlot* output(BuiltinValue b) const;
};

struct DiagnosticFilter {
    std::string rule;
    Severity severity = Severity::Error;
};
/// A `@diagnostic` of a function or a statement, and the source it is over.
struct ScopedFilter {
    DiagnosticFilter filter;
    Span over;
};

struct Module {
    std::string source;
    TypeTable types;
    std::vector<const StructDef*> structs;   // the source's, in its order
    std::vector<const Var*> globals;         // module-scope `var`s, in its order
    std::vector<const Var*> overrides;       // likewise
    std::vector<const Func*> functions;      // a callee before its callers
    std::vector<EntryPoint> entryPoints;     // in the source's order
    std::vector<DiagnosticFilter> filters;   // the diagnostic directives
    std::vector<ScopedFilter> scopedFilters; // of two over one place the smaller is it
    std::vector<std::string> enabled;        // the extensions named by `enable`

    const EntryPoint* entryPoint(std::string_view name) const;
    /// A message with the place `span` is at.
    Message locate(Span span, Severity severity, std::string text) const;

    // What the pointers above and in the trees point to.
    std::deque<Expr> exprs;
    std::deque<Stmt> stmts;
    std::deque<Var> vars;
    std::deque<Func> funcs;
    std::deque<StructDef> structDefs;
};

/// Read and check a module. Null if there is an error in `messages`, which gets
/// the warnings of a good module too.
std::unique_ptr<Module> compile(std::string_view source, const Options& options, std::vector<Message>& messages);

// --- overrides ---------------------------------------------------------------

using OverrideValues = std::unordered_map<const Var*, Value>;

/// The values of an entry point's overrides, from a pipeline's `constants`,
/// which are named by @id or, for an override without one, by name. False, and
/// why, if one is not there, does not fit its type or names no override, or if
/// a workgroup size or an array count comes out below 1.
bool resolveOverrides(const Module& module, const EntryPoint& entry, const std::unordered_map<std::string, double>& constants,
                      OverrideValues& out, std::string& error);

/// The value of a const- or override-expression. Nothing, and why, where the
/// expression is an error with these values.
std::optional<Value> evaluate(const Expr& e, const OverrideValues& overrides, std::string& error);

/// How many elements an array has; 0 for a runtime-sized one.
uint32_t elementCount(const Type* array, const OverrideValues& overrides);
/// The size in bytes of a type with its override-sized arrays counted.
uint64_t sizeOf(const Type* type, const OverrideValues& overrides);
/// A compute entry point's workgroup size.
std::array<uint32_t, 3> workgroupSize(const EntryPoint& entry, const OverrideValues& overrides);

/// The variable memory is in: that of a Reference or a Pointer by way of its
/// members, elements and the lets that hold it. A parameter, for a pointer
/// that is passed in.
const Var* rootOf(const Expr* e);

} // namespace bro::webgpu::wgsl
