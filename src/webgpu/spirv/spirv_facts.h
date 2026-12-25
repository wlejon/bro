#pragma once

// What a function's tree says of its variables, its loops and its indices
// before any code is written: which variables are only values, which loops are
// sure to end, and how large an integer can be.

#include "webgpu/wgsl/wgsl_ast.h"

#include <optional>
#include <unordered_map>
#include <unordered_set>

namespace bro::webgpu::spirv {

using namespace wgsl;

class Facts {
public:
    explicit Facts(const Func& f);

    /// A `var` that keeps what it starts with and is never indexed but by constants: a value.
    bool isValue(const Var* v) const;
    /// One that is indexed, and starts with a constant.
    bool isTable(const Var* v) const;
    /// A let or a parameter whose elements are taken by an index that is not constant.
    bool isIndexed(const Var* v) const;
    /// Whether the loop is sure to end.
    bool ends(const Stmt& loop) const { return finite_.count(&loop) != 0; }
    /// The most an i32 or a u32 can be, where that is known. An i32 that has one is not negative.
    std::optional<uint32_t> most(const Expr& e) const { return most(e, 8); }

private:
    struct Use {
        int writes = 0;
        bool addressed = false;
        bool indexed = false;
    };
    // What a loop's continuing part does to a variable that nothing else changes.
    struct Step {
        const Var* var = nullptr;
        int64_t by = 0;
    };

    void read(const Block& b);
    void read(const Expr* e);
    void loops(const Block& b);
    void counter(const Var& v, const Stmt& loop);
    std::optional<Step> step(const Stmt& loop) const;
    bool endedBy(const Expr& condition, const Step& s) const;
    std::optional<uint32_t> most(const Expr& e, int depth) const;
    std::optional<uint32_t> mostOf(const IoAttributes& io, int component) const;

    const Func& f_;
    std::unordered_map<const Var*, Use> uses_;
    std::unordered_map<const Var*, uint32_t> counters_;
    std::unordered_set<const Stmt*> finite_;
};

} // namespace bro::webgpu::spirv
