#pragma once

#include "webgl/essl/essl_codegen.h"

#include <brass/target/spirv/spirv_ir.hpp>

#include <deque>
#include <initializer_list>
#include <map>
#include <optional>
#include <tuple>

namespace bro::webgl::essl {

using brass::spirv::Id;
using brass::spirv::Inst;

/// Writes one stage. Functions and statements are in essl_codegen.cpp,
/// expressions in essl_codegen_expr.cpp, the built-in functions in
/// essl_codegen_builtins.cpp.
class Generator {
public:
    Generator(const Shader& shader, const Uses& uses, const Plan& plan) : s_(shader), uses_(uses), plan_(plan) {}
    std::vector<uint32_t> run();

private:
    // How a type lies in memory: SPIR-V has another type for each.
    enum class Form : uint8_t { Plain, Columns, Rows };  // the last two in a uniform block, by its matrices

    /// A place in memory: a variable, the way into it, and what of the vector
    /// at its end.
    struct Place {
        Id base = 0;
        spv::StorageClass storage = spv::StorageClassFunction;
        Form form = Form::Plain;
        std::vector<Id> way;
        Type type;                  // at the end of the way
        std::vector<uint8_t> pick;  // some components of the vector there,
        Id component = 0;           // or the one of those that an index chooses
    };

    /// A sampler as an expression names it.
    struct Sampler {
        std::string name;
        Id index = 0;      // into an array of them,
        int fixed = -1;    // or which, if that is constant
    };
    /// A function for the samplers it is called with: they are not values in
    /// SPIR-V, so each set of them has its own.
    struct Instance {
        const Func* func = nullptr;
        std::vector<Sampler> samplers;  // by parameter; empty names for the others
        Id id = 0;
        Id type = 0;
    };
    struct Loop {
        Id merge = 0;
        Id next = 0;       // 0 for a switch
        bool left = false; // something goes to `merge`
    };

    // --- types and constants
    Id type(const Type& t, Form form = Form::Plain);
    Id structType(const StructDef& def, Form form);
    Id imageType(const Type& sampler);
    Id constant(const Type& t, const Value& v, size_t& at);
    Id constant(const Type& t, const Value& v) { size_t at = 0; return constant(t, v, at); }
    Id one(const Type& t);    // of every component
    Id zero(const Type& t) { return m_.c_null(type(t)); }
    Id f32(float v) { return m_.c_f32(v); }
    Id u32(uint32_t v) { return m_.c_u32(v); }
    static uint32_t memberIndex(const StructDef& def, int member);
    static Form formOf(const Field& f, Form in);

    // --- code
    Id emit(spv::Op op, Id type, std::initializer_list<Id> ids);
    Id emit(spv::Op op, Id type, const std::vector<Id>& ids);
    void effect(spv::Op op, std::initializer_list<Id> ids);
    Id ext(uint32_t which, Id type, std::initializer_list<Id> ids);
    void begin(Id label);
    void branch(Id to);
    void branchIf(Id cond, Id yes, Id no);
    void selection(Id merge);
    void end(spv::Op op, Id value = 0);  // of the function here
    Id global(Id pointee, spv::StorageClass storage, Id init = 0);
    Id local(Id pointee);

    // --- functions and statements
    Id instance(const Func& f, const std::vector<Sampler>& samplers);
    void writeFunction(const Instance& in);
    void startFunction(Id id, Id ret, Id fnType, const std::string& name);
    void finishFunction();
    void entry();
    void capture();
    void stmts(const std::vector<const Stmt*>& of);
    void stmt(const Stmt& s);
    void loop(const Stmt& s);
    void switchOn(const Stmt& s);

    // --- variables
    Place variable(const Var& v);
    std::optional<Place> place(const Expr& e);
    Place whole(Id variable, spv::StorageClass storage, const Type& t) const;
    void member(Place& p, int which);
    void element(Place& p, Id index);
    Id pointer(const Place& p);
    Id load(const Place& p);
    Id loadFrom(Id ptr, spv::StorageClass storage, const Type& t, Form form);
    void store(const Place& p, Id value);
    Id builtinValue(BuiltInVar which);
    Id builtinInput(BuiltInVar which, spv::BuiltIn decoration, const Type& t);
    Id push(uint32_t member);
    Id clampIndex(const Expr& index, int count);

    // --- expressions
    Id expr(const Expr& e);
    Id unary(const Expr& e);
    Id binary(Op op, const Type& type, Id a, const Type& at, Id b, const Type& bt);
    Id equal(const Type& t, Id a, Id b);
    Id lazy(const Expr& e);
    Id assign(const Expr& e);
    Id construct(const Expr& e);
    Id call(const Expr& e);
    Id splat(Id scalar, const Type& t);
    Id convert(Id v, const Type& from, Basic to);
    Id extract(Id composite, Id type, uint32_t at) { return extract(composite, type, std::vector<uint32_t>{at}); }
    Id extract(Id composite, Id type, const std::vector<uint32_t>& at);
    Id shuffle(Id v, int n, const uint8_t* pick, Basic basic);
    Id spill(Id value, const Type& t);

    Id builtin(const Expr& e);
    Id modf(const Expr& e);
    Id texture(const Expr& e);
    Sampler sampler(const Expr& e);
    Id sampledImage(const Expr& e);

    const Shader& s_;
    const Uses& uses_;
    const Plan& plan_;
    brass::spirv::Module m_;

    std::map<std::pair<const StructDef*, Form>, Id> structs_;
    std::map<std::tuple<Id, uint32_t, uint32_t>, Id> blockArrays_;  // by element, stride and count
    struct Global { Id id = 0; spv::StorageClass storage = spv::StorageClassPrivate; };
    std::unordered_map<const Var*, Global> globals_;
    struct OutputArray { const Var* var = nullptr; uint32_t location = 0; };
    std::vector<OutputArray> outputArrays_;  // a fragment stage's, each element an output of its own
    std::unordered_map<std::string, Id> samplerVars_;
    std::unordered_map<Id, Id> constantVars_;
    std::unordered_map<std::string, uint32_t> uniformIndex_;
    std::unordered_map<const BlockDef*, Id> blockVars_;
    std::map<std::string, Id> named_;  // the built-in inputs, the default block, the push constants
    std::vector<Id> interface_;
    std::deque<Instance> instances_;
    size_t written_ = 0;

    // The function being written.
    brass::spirv::Function fn_;
    std::vector<Inst> locals_;
    const Instance* in_ = nullptr;
    std::unordered_map<const Var*, Id> here_;          // its variables and parameters
    std::unordered_map<const Var*, Id> samplerIndex_;  // a parameter's, passed beside it
    std::vector<Loop> loops_;
    bool dead_ = false;  // nothing comes here: what is written goes nowhere
};

} // namespace bro::webgl::essl
