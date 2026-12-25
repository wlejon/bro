#pragma once

#include "webgpu/spirv/spirv_facts.h"
#include "webgpu/spirv/spirv_generate.h"
#include "webgpu/wgsl/wgsl_syntax.h"

#include <brass/target/spirv/spirv_ir.hpp>

#include <deque>
#include <initializer_list>
#include <map>
#include <memory>
#include <set>
#include <utility>

namespace bro::webgpu::spirv {

using brass::spirv::Id;
using brass::spirv::Inst;

/// Writes one module. What is module-wide is in spirv_module.cpp, types and
/// constants in spirv_types.cpp, places in memory in spirv_memory.cpp,
/// statements in spirv_statements.cpp, expressions in spirv_expr.cpp and the
/// built-in functions in spirv_builtins.cpp and spirv_textures.cpp.
class Generator {
public:
    Generator(wgsl::Module& module, const GenerateOptions& options) : w_(module), options_(options) {}
    std::vector<uint32_t> run();

private:
    // How a type lies in memory: SPIR-V has another type for each.
    enum class Form : uint8_t { Plain, Storage, Uniform };  // Plain: values, and memory no one else sees

    /// One index on the way into a variable.
    struct Step {
        Id id = 0;
        bool fixed = false;  // a constant, which is the same id in every function
    };

    /// A place in memory. In a uniform buffer a matrix whose columns are less
    /// than 16 bytes apart is `loose`: each column is a member of the structure
    /// that it is in. A loose matrix's place is that structure's, and which
    /// member its first column is.
    struct Place {
        Id base = 0;
        spv::StorageClass storage = spv::StorageClassFunction;
        Form form = Form::Plain;
        const Var* root = nullptr;    // the module's variable it is in; null for a function's
        const Type* whole = nullptr;  // the type of all the variable
        std::vector<Step> way;
        const Type* type = nullptr;   // at the end of the way
        const Type* loose = nullptr;
        uint32_t first = 0;
        Id column = 0;     // of `loose`, chosen as it runs,
        Id component = 0;  // and of that column
    };

    /// How a function is given a pointer or a handle: SPIR-V has neither as a
    /// value, so each way it is called has a function of its own, which knows the
    /// variable, and gets as parameters only the indices that are not constant.
    struct Shape {
        const Var* handle = nullptr;  // a texture or a sampler: the module's
        Place place;                  // of a pointer; its varying ids are not looked at
    };
    /// A function being written, and what it uses.
    struct Code {
        Id id = 0;
        std::set<Id> uses;            // the module's variables
        std::set<const Code*> calls;
    };
    struct Instance : Code {
        const Func* func = nullptr;
        std::vector<Shape> shapes;  // by parameter
    };
    struct Entry : Code {
        const EntryPoint* point = nullptr;
    };
    /// Something `break` or `continue` leaves.
    struct Scope {
        Id merge = 0;
        Id next = 0;        // 0 for a switch
        bool left = false;  // something goes to `merge`
        bool again = false; // something goes to `next`
    };
    struct Slot {
        Id var = 0;
        const Type* type = nullptr;  // the source's
        const Type* as = nullptr;    // the variable's: an f16 crosses as an f32
        BuiltinValue builtin = BuiltinValue::None;
        int param = -1;
        int member = -1;
    };
    struct OverrideIds {
        Id value = 0;  // the constant; for a derived one, what a pipeline gave
        Id other = 0;  // the same constant with another default: the two differ when nothing is given
        Id spec = 0;   // which of them it is, or its own expression, as one constant, if there is such
    };
    struct External {
        Id plane0 = 0, plane1 = 0;
        Place params;
    };
    /// Thrown for what a specialization constant cannot be.
    struct NotSpecial {};

    // --- types and constants
    Id type(const Type* t, Form form = Form::Plain);
    Id structType(const StructDef& def, Form form, bool block);
    void layMember(Id structure, uint32_t member, const Type* t, uint32_t offset, Form form);
    Id blockType(const Type* t, Form form);
    Id imageType(const Type* t);
    Id pointerType(spv::StorageClass storage, Id pointee) { return m_.t_pointer(storage, pointee); }
    static bool isLoose(const Type* t, Form form) { return form == Form::Uniform && t->isMatrix() && t->stride % 16 != 0; }
    static bool holdsLoose(const Type* t, Form form);
    static uint32_t memberIndex(const StructDef& def, int member, Form form);

    Id constant(const Type* t, const Value& v, size_t& at);
    Id constant(const Type* t, const Value& v) { size_t at = 0; return constant(t, v, at); }
    Id number(const Type* t, double v);  // in every component of a scalar or a vector
    Id zero(const Type* t) { return m_.c_null(type(t)); }
    Id u32(uint32_t v) { return m_.c_u32(v); }
    Id boolean(bool v) { return m_.c_bool(v); }

    Id specialize(const Expr& e);  // as a specialization constant; 0 if it cannot be one
    const OverrideIds& override(const Var& v);
    Id overrideValue(const Var& v);
    Id lengthId(const Type* array);  // u32, of one with a fixed length

    // --- code
    Id put(Inst inst);
    Id emit(spv::Op op, Id type, std::initializer_list<Id> ids);
    Id emit(spv::Op op, Id type, const std::vector<Id>& ids);
    void effect(spv::Op op, std::initializer_list<Id> ids);
    Id ext(uint32_t which, Id type, std::initializer_list<Id> ids);
    void begin(Id label);
    void branch(Id to);
    void branchIf(Id cond, Id yes, Id no);
    void selection(Id merge);
    void end(spv::Op op, Id value = 0);
    Id here() const { return fn_.blocks.back().label; }
    Id local(const Type* t);
    Id global(Id pointee, spv::StorageClass storage, Id init = 0);

    // --- the module
    Place variable(const Var& v);
    Id handleVariable(const Var& v);
    const External& external(const Var& v);
    Id bound(Id var, uint32_t group, uint32_t binding, const std::string& name);
    void use(Id var) { code_->uses.insert(var); }
    const Facts& facts(const Func& f);
    void writeInstance(Instance& in);
    void writeEntry(Entry& entry);
    void start(Id ret, const std::vector<Id>& params, const std::string& name);
    void finish();
    void closeEntry(const Entry& entry);
    Id dimension(const Expr& e);
    void sizeWorkgroups();
    Id builtinInput(BuiltinValue b, const Type* t);
    Slot slot(const EntryPoint& e, const IoSlot& io, bool output);
    void readInputs(const EntryPoint& e);
    void writeOutputs(const Expr* result);
    void clearWorkgroup(const EntryPoint& e);
    Instance& instance(const Func& f, std::vector<Shape> shapes);

    // --- statements
    void block(const Block& b);
    void stmt(const Stmt& s);
    void assign(const Stmt& s);
    void ifElse(const Stmt& s);
    void loop(const Stmt& s);
    void switchOn(const Stmt& s);
    void declare(const Var& v);
    void after(Id merge, bool reached);  // go on at `merge`, if anything comes there

    // --- memory
    Place place(const Expr& e);
    Place whole(Id variable, spv::StorageClass storage, const Type* t) const;
    void member(Place& p, int which);
    void element(Place& p, const Expr& index);
    void enter(Place& p, Step at, const Type* t);  // the element there, of type `t`
    Place table(const Expr& constant);
    Step bounded(const Expr& index, const Place& p);
    Id arrayLength(const Place& p);
    Id pointer(const Place& p);
    Id load(const Place& p);
    void store(const Place& p, Id value);

    // --- expressions
    Id expr(const Expr& e);
    Id part(const Expr& e);         // of a value: Member and Index, down to what they are of
    Place memoryOf(const Expr& e);  // the same, of a value put into memory
    Id unary(const Expr& e);
    Id binary(Op op, const Type* rt, Id a, const Type* at, const Expr* ae, Id b, const Expr& be);  // ae: a's, if it has one
    Id divide(Op op, const Type* rt, Id a, const Expr* ae, Id b, const Expr& be);
    Id compare(Op op, const Type* t, Id a, Id b);
    Id lazy(const Expr& e);
    bool isCheap(const Expr& e, int depth = 5) const;
    Id construct(const Expr& e);
    Id call(const Expr& e);
    Id convert(Id v, const Type* from, const Type* to);
    Id bitcast(Id v, const Type* from, const Type* to);
    Id bits(Id v, const Type* from) { return bitcast(v, from, w_.types.withScalar(from, w_.types.u32())); }
    Id splat(Id scalar, const Type* t);
    Id widen(Id v, const Type* from, const Type* to) { return from->isScalar() && to->isVector() ? splat(v, to) : v; }
    Id extract(Id composite, const Type* t, std::initializer_list<uint32_t> at);
    Id shuffle(Id a, Id b, const Type* t, std::initializer_list<uint32_t> pick);
    Id addUp(Id v, const Type* t);  // the components of a vector of integers

    Id builtin(const Expr& e);
    Id packing(const Expr& e);
    Id bytes(Id word, bool isSigned);  // a word's four, as a vector
    Id atomic(const Expr& e);
    void barrier(uint32_t memory);
    Id subgroup(const Expr& e);

    Id texture(const Expr& e);
    Id sample(const Expr& e);
    Id textureQuery(const Expr& e);
    Id textureLoad(const Expr& e);
    Id textureStore(const Expr& e);
    Id externalTexture(const Expr& e);
    Id externalColor(Id c0, Id c1, const External& x);
    Id externalPlace(const External& x, Id uv);
    const Var* handle(const Expr& e) const;
    Id image(const Var& v);
    Id sampled(Id image, const Type* t, Id sampler);
    Id imageSize(Id image, const Type* t, Id level);
    Id level(Id image, const Expr& e, Id value);
    std::vector<Id> textureArgs(const Expr& e);  // 0 for a texture or a sampler
    Id texel(const Expr& e, const std::vector<Id>& args, const Type*& t);
    Id insideHalfTexel(Id image, const Type* t, Id uv);
    const Type* vec(const Type* scalar, int n) { return w_.types.vec(scalar, n); }

    wgsl::Module& w_;
    const GenerateOptions options_;
    brass::spirv::Module m_{0x00010600};

    std::map<std::pair<const Type*, Form>, Id> types_;
    std::map<std::pair<const Type*, Form>, Id> blocks_;
    std::map<const Type*, Id> lengths_;
    std::map<uint32_t, Id> halves_;
    std::unordered_map<const Var*, OverrideIds> overrides_;
    std::unordered_map<const Var*, Place> globals_;
    std::unordered_map<const Var*, Id> handles_;
    std::map<const Var*, External> externals_;
    std::map<Id, Id> tables_;  // a constant as a variable, to be indexed
    std::unordered_map<const Func*, std::unique_ptr<Facts>> facts_;
    std::map<std::pair<const Func*, std::vector<uint64_t>>, Instance*> instanceOf_;
    std::deque<Instance> instances_;
    std::deque<Entry> entries_;
    StructDef paramsDef_;
    const Type* paramsType_ = nullptr;
    bool storageBarriers_ = false;
    bool textureBarriers_ = false;

    // The function being written.
    brass::spirv::Function fn_;
    std::vector<Inst> locals_;
    Code* code_ = nullptr;
    const EntryPoint* entry_ = nullptr;  // null in any other
    const Facts* known_ = nullptr;
    std::vector<Slot> outputs_;
    std::map<BuiltinValue, Id> builtinInputs_;
    std::unordered_map<const Var*, Id> values_;
    std::unordered_map<const Var*, Place> places_;        // its own variables, and pointers
    std::unordered_map<const Var*, Id> spills_;           // values that are indexed as they run
    std::unordered_map<const Var*, const Var*> handed_;   // textures and samplers it was given
    std::vector<Scope> scopes_;
    bool dead_ = false;     // nothing comes here: what is written goes nowhere
    bool special_ = false;  // writing a specialization constant, not code
};

} // namespace bro::webgpu::spirv
