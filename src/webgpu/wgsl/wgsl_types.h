#pragma once

// The types of WGSL. There is one object per type, owned by the module's
// TypeTable, so two types are the same when their pointers are.

#include <cstdint>
#include <deque>
#include <map>
#include <string>
#include <string_view>
#include <tuple>
#include <vector>

namespace bro::webgpu::wgsl {

struct Expr;
struct Type;
struct Var;

/// A stretch of the source, in bytes. Module::locate says which line it is on.
struct Span {
    uint32_t begin = 0;
    uint32_t end = 0;
};

enum class TypeKind : uint8_t {
    Void,  // what a function without a result gives
    Bool, AbstractInt, AbstractFloat, I32, U32, F32, F16,
    Vector, Matrix, Array, Struct, Atomic,
    Pointer, Reference,
    Sampler, SamplerComparison, Texture,
};

enum class AddressSpace : uint8_t { None, Function, Private, Workgroup, Uniform, Storage, Handle };
enum class Access : uint8_t { Read, Write, ReadWrite };

enum class TextureKind : uint8_t { Sampled, Multisampled, Depth, DepthMultisampled, Storage, External };
enum class TextureDim : uint8_t { D1, D2, D2Array, D3, Cube, CubeArray };

enum class TexelFormat : uint8_t {
    None,
    R8Unorm, R8Snorm, R8Uint, R8Sint, R16Unorm, R16Snorm, R16Uint, R16Sint, R16Float,
    Rg8Unorm, Rg8Snorm, Rg8Uint, Rg8Sint, R32Uint, R32Sint, R32Float,
    Rg16Unorm, Rg16Snorm, Rg16Uint, Rg16Sint, Rg16Float,
    Rgba8Unorm, Rgba8Snorm, Rgba8Uint, Rgba8Sint, Bgra8Unorm,
    Rgb10a2Uint, Rgb10a2Unorm, Rg11b10Ufloat, Rg32Uint, Rg32Sint, Rg32Float,
    Rgba16Unorm, Rgba16Snorm, Rgba16Uint, Rgba16Sint, Rgba16Float, Rgba32Uint, Rgba32Sint, Rgba32Float,
};

enum class BuiltinValue : uint8_t {
    None, VertexIndex, InstanceIndex, ClipDistances, Position, FrontFacing, FragDepth, PrimitiveIndex, SampleIndex, SampleMask,
    LocalInvocationId, LocalInvocationIndex, GlobalInvocationId, WorkgroupId, NumWorkgroups,
    SubgroupInvocationId, SubgroupSize, SubgroupId, NumSubgroups,
};
enum class Interpolation : uint8_t { Perspective, Linear, Flat };
enum class Sampling : uint8_t { Center, Centroid, Sample, First, Either };

/// How a parameter, a result or a structure's member meets the pipeline: at a
/// location, or as a built-in value.
struct IoAttributes {
    int location = -1;
    int blendSrc = -1;
    BuiltinValue builtin = BuiltinValue::None;
    Interpolation interpolation = Interpolation::Perspective;  // Flat for integers, always
    Sampling sampling = Sampling::Center;                      // First or Either for Flat
    bool invariant = false;
    bool interpolated = false;  // @interpolate was written

    bool any() const { return location >= 0 || builtin != BuiltinValue::None; }
};

struct StructMember {
    std::string name;
    const Type* type = nullptr;
    uint32_t offset = 0;  // in memory, @align and @size included
    uint32_t align = 0;
    uint32_t size = 0;    // what the member takes, which @size can make more than its type's
    IoAttributes io;
    Span span;
};

struct StructDef {
    std::string name;
    std::vector<StructMember> members;
    uint32_t align = 1;
    uint32_t size = 0;  // with one element, if the last member is a runtime-sized array
    Span span;

    int find(std::string_view member) const;
};

struct Type {
    TypeKind kind = TypeKind::Void;
    uint8_t cols = 1;  // of a matrix
    uint8_t rows = 1;  // of a vector its width, of a matrix its rows

    /// Vector: its component. Matrix: its column. Array: its element. Atomic:
    /// what it holds. Pointer, Reference: the type in memory. Texture: the type
    /// of a sampled, stored or depth component (f32, i32 or u32).
    const Type* element = nullptr;
    /// The component of a vector or a matrix; a scalar's is itself.
    const Type* scalar = nullptr;

    /// Of an array. 0 with a countExpr: an override expression says how many
    /// (elementCount works it out). 0 without: runtime-sized.
    uint32_t count = 0;
    const Expr* countExpr = nullptr;

    AddressSpace space = AddressSpace::None;  // of a pointer or a reference
    Access access = Access::Read;             // of those and of a storage texture

    TextureKind texture = TextureKind::Sampled;
    TextureDim dim = TextureDim::D2;
    TexelFormat format = TexelFormat::None;

    const StructDef* def = nullptr;

    /// WGSL's layout. `stride` is an array's or a matrix's. A runtime-sized or
    /// override-sized array has its element's stride as its size.
    uint32_t align = 0;
    uint32_t size = 0;
    uint32_t stride = 0;

    bool constructible = false;   // a value of it can be made, passed and held by a `let`
    bool hostShareable = false;   // may lie in a buffer
    bool fixedFootprint = false;  // its size is known once overrides are
    bool abstract_ = false;       // is or holds an abstract numeric
    bool hasAtomic = false;

    bool isScalar() const { return kind >= TypeKind::Bool && kind <= TypeKind::F16; }
    bool isAbstract() const { return abstract_; }
    bool isInteger() const { return kind == TypeKind::AbstractInt || kind == TypeKind::I32 || kind == TypeKind::U32; }
    bool isFloat() const { return kind == TypeKind::AbstractFloat || kind == TypeKind::F32 || kind == TypeKind::F16; }
    bool isNumeric() const { return isInteger() || isFloat(); }
    bool isVector() const { return kind == TypeKind::Vector; }
    bool isMatrix() const { return kind == TypeKind::Matrix; }
    bool isArray() const { return kind == TypeKind::Array; }
    bool isRuntimeArray() const { return isArray() && !count && !countExpr; }
    bool isStruct() const { return kind == TypeKind::Struct; }
    bool isPointer() const { return kind == TypeKind::Pointer; }
    bool isReference() const { return kind == TypeKind::Reference; }
    bool isTexture() const { return kind == TypeKind::Texture; }
    bool isSampler() const { return kind == TypeKind::Sampler || kind == TypeKind::SamplerComparison; }
    bool isHandle() const { return isTexture() || isSampler(); }
    bool isDepthTexture() const { return isTexture() && (texture == TextureKind::Depth || texture == TextureKind::DepthMultisampled); }
    bool isArrayedTexture() const { return isTexture() && (dim == TextureDim::D2Array || dim == TextureDim::CubeArray); }
    /// Scalars and vectors: their number of components.
    int width() const { return kind == TypeKind::Vector ? rows : 1; }
};

/// Makes types and keeps them. A code generator may ask it for more.
class TypeTable {
public:
    TypeTable();
    TypeTable(const TypeTable&) = delete;
    TypeTable& operator=(const TypeTable&) = delete;

    /// A type that its kind says all of: void, a scalar, a sampler.
    const Type* basic(TypeKind kind) const { return basic_[static_cast<size_t>(kind)]; }
    const Type* boolean() const { return basic(TypeKind::Bool); }
    const Type* i32() const { return basic(TypeKind::I32); }
    const Type* u32() const { return basic(TypeKind::U32); }
    const Type* f32() const { return basic(TypeKind::F32); }

    /// `width` 1 gives the scalar itself.
    const Type* vec(const Type* scalar, int width);
    const Type* mat(const Type* scalar, int cols, int rows);
    const Type* array(const Type* element, uint32_t count);
    const Type* runtimeArray(const Type* element);
    /// Sized by an override expression: one type for each override used by name
    /// alone, and a type of its own for any other expression.
    const Type* overrideArray(const Type* element, const Expr* count);
    const Type* atomic(const Type* element);
    const Type* pointer(AddressSpace space, const Type* store, Access access);
    const Type* reference(AddressSpace space, const Type* store, Access access);
    const Type* texture(TextureKind kind, TextureDim dim, const Type* component);
    const Type* storageTexture(TextureDim dim, TexelFormat format, Access access);
    /// The type of a structure whose members are all there and laid out.
    const Type* structure(const StructDef* def);

    /// The structures modf, frexp and atomicCompareExchangeWeak give.
    const Type* modfResult(const Type* t);
    const Type* frexpResult(const Type* t);
    const Type* exchangeResult(const Type* t);

    /// `t` with its shape kept and its component changed.
    const Type* withScalar(const Type* t, const Type* scalar);
    /// What an abstract type is where nothing says otherwise: i32 and f32. A
    /// concrete type is itself.
    const Type* concrete(const Type* t);

    /// Offsets, alignment and size for a structure's members. A member's align
    /// and size are kept if they are set already.
    static void layOut(StructDef& def);

private:
    using Key = std::tuple<TypeKind, uint32_t, const void*, uint32_t, const void*, uint32_t>;
    Type* intern(const Key& key, bool& made);
    const Type* memory(TypeKind kind, AddressSpace space, const Type* store, Access access);
    const Type* result(const char* what, const Type* t, std::vector<StructMember> members);

    const Type* basic_[static_cast<size_t>(TypeKind::Texture) + 1] = {};
    std::deque<Type> types_;
    std::map<Key, Type*> index_;
    std::deque<StructDef> results_;
    std::map<std::string, const Type*> resultTypes_;
    std::map<const Type*, const Type*> concreteResults_;
};

/// The type as the source writes it.
std::string typeName(const Type* t);
/// How many scalars a value of the type is made of. 0 for one of no fixed size.
uint64_t componentCount(const Type* t);

inline uint32_t roundUp(uint32_t align, uint32_t n) { return align ? (n + align - 1) / align * align : n; }

const char* spelling(AddressSpace space);
const char* spelling(Access access);
const char* spelling(TexelFormat format);
const char* spelling(BuiltinValue value);
/// None if it is no format's name.
TexelFormat texelFormat(std::string_view name);
/// What a texel of the format is read as.
TypeKind texelComponent(TexelFormat format);
BuiltinValue builtinValue(std::string_view name);

} // namespace bro::webgpu::wgsl
