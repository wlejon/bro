#pragma once

#include "embed/embed.h"
#include "check/layout_solver.h"
#include "check/solve_fn.h"

#include <verify/bv_solver.hpp>

#include <cstddef>
#include <cstdint>
#include <functional>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace bro::bronze_host {

struct SolveJsFormatOpts {
    bool preferBigInt = false;
    bool isUnsigned = false;
    bool use64Bit = false;
};

struct ParsedLayoutCall {
    enum class Mode : uint8_t { Spec, PredicateOnly, VarListPredicate };
    Mode mode = Mode::Spec;
    bronze::check::LayoutSpec spec;
    std::vector<std::string> varNames;
    std::string predicateSrc;
    bronze::check::SolveOptions predOpts;
};

// Shared helpers implemented in host_solve_opts.cpp
bool extractJsFunctionSource(bronze::Value fnOrStr, std::string& outSource, std::string& outErr);
// A method's toString() is its definition (`dbl() { ... }`, `get x() { ... }`,
// `async f() { ... }`), not a function: made a function expression of it.
std::string methodSourceAsFunction(std::string src);
std::vector<std::string> getSolveObjectKeys(bronze::Value obj);
bool parseSolveOptions(bronze::Value optsVal,
                       bronze::check::SolveOptions& opts,
                       SolveJsFormatOpts& fmtOpts,
                       std::string& errOut);

bronze::Value makeInt64JsArray(const std::vector<int64_t>& vals);
bronze::Value makeSolveIntValue(int64_t val, const SolveJsFormatOpts& fmt);
bronze::Value buildSolveResultJs(const bronze::check::SolveResult& res,
                                 const SolveJsFormatOpts& fmt);
bronze::Value buildSolveWithCertJs(const bronze::check::SolveResult& res,
                                   const SolveJsFormatOpts& fmt);
bronze::Value buildSolveAllJs(const bronze::check::SolveAllResult& all,
                              const SolveJsFormatOpts& fmt);

// Shared helpers implemented in host_solve_layout.cpp
bool parseLayoutCallArgs(std::span<const bronze::Value> args,
                         ParsedLayoutCall& outCall,
                         std::string& outErr);
bronze::Value buildLayoutSolutionJsObject(const bronze::check::LayoutSolution& sol);
bronze::Value buildLayoutCertJsObject(const bronze::check::LayoutSolution& sol);

// Attachment & async lifecycle hooks
void attachBroSolveApis(bronze::Value broObj);
void attachBroLayoutApis(bronze::Value broObj);
void attachBroRewriteApis(bronze::Value broObj);
void attachBroSolveAsyncApis(bronze::Value broObj);
void attachBroLayoutAsyncApis(bronze::Value layoutObj);
void attachBroSolverSessionApi(bronze::Value broObj);

using AsyncResultBuilder = std::function<bronze::Value(std::string& outErr)>;
bronze::Value launchCustomSolveAsync(std::function<AsyncResultBuilder()> workFn);

void drainSolveAsyncCompletions();
bool hasSolveAsyncInFlight();
void cancelSolveAsyncForReload();

// Lower an arbitrary multi-statement JS predicate function (local vars, if/else,
// bounded loops, single or multiple object parameters) into a reusable BVContext
// builder callback using bronze::check::prepareSolverContext.
using BvConstraintBuilderFn = std::function<brass::verify::BVNodeId(
    brass::verify::BVContext&,
    const std::unordered_map<std::string, brass::verify::BVNodeId>&)>;

bool lowerJsFunctionToBvCallback(std::string_view jsSource,
                                 std::vector<std::string>& ioFieldNames,
                                 bool& outPositional,
                                 BvConstraintBuilderFn& outBuilder,
                                 std::string& outErr);

}  // namespace bro::bronze_host
